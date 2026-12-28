// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Standalone Host Self-Test Harness for Xiaomi Pad 5 Pro 12.4 (dagu) Board Drivers.
 *
 * Compiles and executes with zero kernel dependencies on Linux, WSL, macOS, or Windows:
 *   clang -std=c11 -Wall -Wextra -Werror scripts/dagu-drivers/DaguDriversSelfTest.c -o dagu_selftest
 *   ./dagu_selftest
 *
 * Verifies:
 *   1. Himax HX83121 SPI framing, ICID probe, 56-byte checksum & 10-finger 1600x2560 clamping
 *   2. Dual KTZ8866 lockstep I2C backlight init, 11-bit LSB-before-MSB latching, gamma curve & faults
 *   3. QCA6390 Wi-Fi 6 PCIe0/MHI rail sequence & Bluetooth 5.2 SE5 UART HCI H4 / 3 Mbps switch
 *   4. Quad CS35L41 (TL/TR on SE3, BR/BL on SE1) boost 4000 mA, TDM slots, 0.125 dB volume & BE32 wire format
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#include "DaguBoardHardware.h"
#include "DaguTlmmSm8250.h"
#include "DaguGeniBus.h"
#include "DaguGpuAdreno650.h"
#include "DaguDynamicScheduler.h"
#include "DaguTouchHimax.h"
#include "DaguBacklightKtz8866.h"
#include "DaguWirelessQca6390.h"
#include "DaguAudioCs35l41.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, msg) do { \
    if (cond) { g_pass++; } \
    else { g_fail++; fprintf(stderr, "FAIL: %s (line %d)\n", msg, __LINE__); } \
} while (0)

/* ==================== 1. Himax HX83121 Mock & Tests ==================== */
typedef struct {
    int reset_lows;
    int reset_highs;
    uint32_t last_ahb_addr;
    uint32_t mock_icid;
} mock_hx_ctx_t;

static int mock_hx_xfer(void *vctx, const uint8_t *tx, uint8_t *rx, size_t len) {
    mock_hx_ctx_t *c = (mock_hx_ctx_t *)vctx;
    if (len >= 6U && tx[0] == HX_SPI_CMD_WRITE && tx[1] == HX_REG_AHB_ADDR) {
        c->last_ahb_addr = (uint32_t)tx[2]
                         | ((uint32_t)tx[3] << 8)
                         | ((uint32_t)tx[4] << 16)
                         | ((uint32_t)tx[5] << 24);
    } else if (len >= 7U && tx[0] == HX_SPI_CMD_READ && tx[1] == HX_REG_AHB_RDATA) {
        rx[3] = (uint8_t)(c->mock_icid & 0xFFU);
        rx[4] = (uint8_t)((c->mock_icid >> 8) & 0xFFU);
        rx[5] = (uint8_t)((c->mock_icid >> 16) & 0xFFU);
        rx[6] = (uint8_t)((c->mock_icid >> 24) & 0xFFU);
    }
    return 0;
}
static void mock_hx_reset(void *vctx, int high) {
    mock_hx_ctx_t *c = (mock_hx_ctx_t *)vctx;
    if (high) c->reset_highs++; else c->reset_lows++;
}
static void mock_delay(void *vctx, uint32_t ms) { (void)vctx; (void)ms; }

static void test_himax_touch(void) {
    mock_hx_ctx_t ctx = { 0, 0, 0, 0x83121A02U };
    dagu_hx_spi_ops_t ops = { &ctx, mock_hx_xfer, mock_hx_reset, mock_delay };
    uint32_t icid = 0;

    CHECK(dagu_hx_probe(&ops, &icid) == 0, "hx83121 probe returns 0 for 0x83121A02");
    CHECK(icid == 0x83121A02U, "hx83121 read back expected ICID");
    CHECK(ctx.last_ahb_addr == HX_AHB_ICID_ADDR, "hx83121 queried AHB 0x900000D0");
    CHECK(ctx.reset_lows == 1 && ctx.reset_highs == 1, "hx83121 pulsed reset GPIO 100");

    ctx.mock_icid = 0xDEADBEEFU;
    CHECK(dagu_hx_probe(&ops, &icid) == -5, "hx83121 rejects unknown ICID");

    uint8_t pkt[HX_PACKET_BYTES];
    memset(pkt, 0x00, sizeof(pkt));
    CHECK(dagu_hx_verify_checksum(pkt, sizeof(pkt)) == 0, "hx83121 rejects all-zero bus error");
    memset(pkt, 0xFF, sizeof(pkt));
    CHECK(dagu_hx_verify_checksum(pkt, sizeof(pkt)) == 0, "hx83121 rejects all-0xFF bus error");

    /* Construct valid 2-finger packet (contact 0 in-bounds, contact 1 out-of-bounds clamped, palm=1) */
    memset(pkt, 0xFF, HX_PT_DATA_BYTES);
    memset(pkt + HX_PT_DATA_BYTES, 0x00, HX_PACKET_BYTES - HX_PT_DATA_BYTES);
    pkt[0] = (uint8_t)(800 >> 8);  pkt[1] = (uint8_t)(800 & 0xFF);
    pkt[2] = (uint8_t)(1280 >> 8); pkt[3] = (uint8_t)(1280 & 0xFF);
    pkt[4] = (uint8_t)(2000 >> 8); pkt[5] = (uint8_t)(2000 & 0xFF);
    pkt[6] = (uint8_t)(3000 >> 8); pkt[7] = (uint8_t)(3000 & 0xFF);
    pkt[HX_PT_DATA_BYTES + 0] = 24U;
    pkt[HX_PT_DATA_BYTES + 1] = 32U;
    pkt[52] = 0x82U; /* palm bit + 2 contacts */
    uint32_t sum = 0;
    for (size_t i = 0; i < HX_PACKET_BYTES - 1U; i++) sum += pkt[i];
    pkt[HX_PACKET_BYTES - 1U] = (uint8_t)((256U - (sum & 0xFFU)) & 0xFFU);

    dagu_hx_frame_t frame;
    CHECK(dagu_hx_parse_packet(pkt, sizeof(pkt), &frame) == 0, "hx83121 parses valid 56-byte frame");
    CHECK(frame.checksum_ok == 1 && frame.palm == 1 && frame.count == 2, "hx83121 count=2 palm=1");
    CHECK(frame.contacts[0].x == 800 && frame.contacts[0].y == 1280 && frame.contacts[0].width == 24, "hx83121 contact 0 coords");
    CHECK(frame.contacts[1].x == 1599 && frame.contacts[1].y == 2559, "hx83121 contact 1 clamped to 1599x2559");

    pkt[10] ^= 0x01U;
    CHECK(dagu_hx_parse_packet(pkt, sizeof(pkt), &frame) == -2, "hx83121 rejects corrupted checksum");
}

/* ==================== 2. Dual KTZ8866 Mock & Tests ==================== */
typedef struct {
    int hwen;
    uint8_t regs[2][32];
    int lsb_before_msb_ok;
    int saw_lsb[2];
} mock_ktz_ctx_t;

static int mock_ktz_write(void *vctx, dagu_bl_bus_t bus, uint8_t addr, uint8_t reg, uint8_t val) {
    mock_ktz_ctx_t *c = (mock_ktz_ctx_t *)vctx;
    if (addr != DAGU_BL_I2C_ADDR || reg >= 32U) return -1;
    if (reg == KTZ8866_REG_BL_BRT_LSB) c->saw_lsb[bus] = 1;
    if (reg == KTZ8866_REG_BL_BRT_MSB) {
        if (!c->saw_lsb[bus]) c->lsb_before_msb_ok = 0;
        c->saw_lsb[bus] = 0;
    }
    c->regs[bus][reg] = val;
    return 0;
}
static int mock_ktz_read(void *vctx, dagu_bl_bus_t bus, uint8_t addr, uint8_t reg, uint8_t *val) {
    mock_ktz_ctx_t *c = (mock_ktz_ctx_t *)vctx;
    if (addr != DAGU_BL_I2C_ADDR || reg >= 32U) return -1;
    *val = c->regs[bus][reg];
    return 0;
}
static void mock_ktz_hwen(void *vctx, int high) { ((mock_ktz_ctx_t *)vctx)->hwen = high; }

static void test_dual_ktz8866(void) {
    mock_ktz_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.lsb_before_msb_ok = 1;
    ctx.regs[0][KTZ8866_REG_DEVICE_ID] = 0x11U;
    ctx.regs[1][KTZ8866_REG_DEVICE_ID] = 0x11U;
    dagu_ktz_i2c_ops_t ops = { &ctx, mock_ktz_write, mock_ktz_read, mock_ktz_hwen, mock_delay };
    dagu_ktz_state_t st;

    CHECK(dagu_ktz_percent_to_level(0) == 0, "ktz8866 0% -> 0");
    CHECK(dagu_ktz_percent_to_level(1) == 16, "ktz8866 1% -> floor 16");
    CHECK(dagu_ktz_percent_to_level(100) == 2047, "ktz8866 100% -> 2047");
    CHECK(dagu_ktz_percent_to_level(50) > 400 && dagu_ktz_percent_to_level(50) < 700, "ktz8866 50% perceptual curve");

    CHECK(dagu_ktz_init(&ops, &st, 1029U) == 0, "ktz8866 dual init succeeds");
    CHECK(ctx.hwen == 1, "ktz8866 asserted HWEN GPIO 139");
    CHECK(ctx.regs[0][KTZ8866_REG_BL_BRT_LSB] == (1029U & 7U) &&
          ctx.regs[1][KTZ8866_REG_BL_BRT_LSB] == (1029U & 7U), "ktz8866 A/B LSB lockstep");
    CHECK(ctx.regs[0][KTZ8866_REG_BL_BRT_MSB] == (1029U >> 3) &&
          ctx.regs[1][KTZ8866_REG_BL_BRT_MSB] == (1029U >> 3), "ktz8866 A/B MSB lockstep");
    CHECK(dagu_ktz_set_level(&ops, &st, 0U) == 0 && st.enabled == 0 &&
          ctx.regs[0][KTZ8866_REG_BL_EN] == 0x00U && ctx.regs[1][KTZ8866_REG_BL_EN] == 0x00U, "ktz8866 level 0 disables both ICs");
    CHECK(dagu_ktz_set_level(&ops, &st, 2047U) == 0 && st.enabled == 1 &&
          ctx.regs[0][KTZ8866_REG_BL_EN] == KTZ8866_BL_EN_ALL_CH, "ktz8866 max level re-enables both ICs");
    CHECK(ctx.lsb_before_msb_ok == 1, "ktz8866 always writes LSB before MSB");
}

/* ==================== 3. QCA6390 Wi-Fi 6 + BT 5.2 Mock & Tests ==================== */
typedef struct {
    uint32_t s6_uv;
    uint32_t s5_uv;
    int wlan_en;
    int bt_rst;
    uint32_t mock_vid_did;
    uint32_t baud;
    uint8_t last_tx[16];
    size_t last_tx_len;
} mock_qca_ctx_t;

static int mock_qca_rail(void *vctx, const char *rail, uint32_t uv) {
    mock_qca_ctx_t *c = (mock_qca_ctx_t *)vctx;
    if (strcmp(rail, "pm8150_s6") == 0) c->s6_uv = uv;
    if (strcmp(rail, "pm8150_s5") == 0) c->s5_uv = uv;
    return 0;
}
static void mock_qca_wlan_en(void *vctx, int high) { ((mock_qca_ctx_t *)vctx)->wlan_en = high; }
static void mock_qca_bt_rst(void *vctx, int high) { ((mock_qca_ctx_t *)vctx)->bt_rst = high; }
static int mock_qca_sw_ctrl(void *vctx, int *lv) { (void)vctx; *lv = 1; return 0; }
static int mock_qca_pcie_r32(void *vctx, uint32_t off, uint32_t *val) {
    mock_qca_ctx_t *c = (mock_qca_ctx_t *)vctx;
    if (off == 0U) { *val = c->mock_vid_did; return 0; }
    return -1;
}
static int mock_qca_mhi_r32(void *vctx, uint32_t reg, uint32_t *val) {
    (void)vctx;
    if (reg == QCA6390_MHI_REG_MHISTATUS) { *val = (QCA6390_MHI_STATE_READY << QCA6390_MHI_STATE_SHIFT); return 0; }
    if (reg == QCA6390_MHI_REG_BHI_EXECENV) { *val = QCA6390_MHI_EXECENV_AMSS; return 0; }
    return -1;
}
static int mock_qca_set_baud(void *vctx, uint32_t baud) { ((mock_qca_ctx_t *)vctx)->baud = baud; return 0; }
static int mock_qca_uart_tx(void *vctx, const uint8_t *buf, size_t len) {
    mock_qca_ctx_t *c = (mock_qca_ctx_t *)vctx;
    if (len <= sizeof(c->last_tx)) { memcpy(c->last_tx, buf, len); c->last_tx_len = len; }
    return 0;
}
static int mock_qca_uart_rx(void *vctx, uint8_t *buf, size_t max_len, size_t *got) {
    (void)vctx;
    static const uint8_t kVerEvt[16] = {
        0x04, 0xFF, 0x0D, 0x00,
        0x01, 0x00, 0x00, 0x00,
        0x02, 0x00,
        0x01, 0x02,
        0x10, 0x01, 0x02, 0x40
    };
    if (max_len < sizeof(kVerEvt)) return -1;
    memcpy(buf, kVerEvt, sizeof(kVerEvt));
    *got = sizeof(kVerEvt);
    return 0;
}

static void test_qca6390_wireless(void) {
    mock_qca_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.mock_vid_did = ((uint32_t)QCA6390_PCI_DEVICE_ID << 16) | QCA6390_PCI_VENDOR_ID;

    dagu_qca_wifi_ops_t wops = { &ctx, mock_qca_rail, mock_qca_wlan_en, mock_delay, mock_qca_pcie_r32, mock_qca_mhi_r32 };
    dagu_qca_wifi_state_t wst;
    CHECK(dagu_qca_wifi_probe(&wops, &wst) == 0, "qca6390 wifi probe passes");
    CHECK(ctx.s6_uv == 950000U && ctx.s5_uv == 2000000U && ctx.wlan_en == 1, "qca6390 dagu rails 950mV/2000mV + WLAN_EN");
    CHECK(wst.vendor_id == 0x17CBU && wst.device_id == 0x1101U && wst.link_up == 1, "qca6390 PCIe VID:DID 17CB:1101");
    CHECK(wst.mhi_state == QCA6390_MHI_STATE_READY && wst.exec_env == QCA6390_MHI_EXECENV_AMSS, "qca6390 MHI READY/AMSS");

    ctx.mock_vid_did = 0xFFFFFFFFU;
    CHECK(dagu_qca_wifi_probe(&wops, &wst) == -5, "qca6390 rejects missing PCIe device");

    dagu_qca_bt_ops_t bops = {
        &ctx, mock_qca_rail, mock_qca_bt_rst, mock_qca_sw_ctrl, mock_delay,
        mock_qca_set_baud, mock_qca_uart_tx, mock_qca_uart_rx
    };
    dagu_qca_bt_version_t bver;
    CHECK(dagu_qca_bt_probe(&bops, &bver) == 0, "qca6390 bt probe passes");
    CHECK(bver.soc_id == 0x40020110U && bver.rom_version == 0x0201U && bver.sw_ctrl_high == 1, "qca6390 bt version parsed");
    CHECK(bver.baudrate == 3000000U && ctx.baud == 3000000U, "qca6390 bt switched to 3 Mbps");
    CHECK(ctx.last_tx_len == 5U && ctx.last_tx[0] == 0x01 && ctx.last_tx[1] == 0x48 && ctx.last_tx[2] == 0xFC && ctx.last_tx[4] == 0x0E,
          "qca6390 bt sent exact HCI SET_BAUDRATE 3Mbps command (0x0E)");
}

/* ==================== 4. Quad CS35L41 Audio Mock & Tests ==================== */
typedef struct {
    int rst_seen[4];
    uint32_t ipk[4];
    uint32_t slot[4];
    uint32_t hiz[4];
    uint32_t vol[4];
} mock_amp_ctx_t;

static int find_amp_idx(dagu_amp_bus_t bus, uint8_t addr) {
    const dagu_amp_desc_t *t = dagu_cs35l41_topology();
    for (int i = 0; i < 4; i++) {
        if (t[i].bus == bus && t[i].i2c_addr == addr) return i;
    }
    return -1;
}
static int mock_amp_write(void *vctx, dagu_amp_bus_t bus, uint8_t addr, uint32_t reg, uint32_t val) {
    mock_amp_ctx_t *c = (mock_amp_ctx_t *)vctx;
    int idx = find_amp_idx(bus, addr);
    if (idx < 0) return -1;
    if (reg == CS35L41_REG_BSTCVRT_PEAK_CUR) c->ipk[idx] = val;
    if (reg == CS35L41_REG_SP_FRAME_RX_SLOT) c->slot[idx] = val;
    if (reg == CS35L41_REG_SP_HIZ_CTRL) c->hiz[idx] = val;
    if (reg == CS35L41_REG_AMP_DIG_VOL_CTRL) c->vol[idx] = val;
    return 0;
}
static int mock_amp_read(void *vctx, dagu_amp_bus_t bus, uint8_t addr, uint32_t reg, uint32_t *val) {
    (void)vctx;
    if (find_amp_idx(bus, addr) < 0) return -1;
    if (reg == CS35L41_REG_DEVID) { *val = CS35L41_DEVID_B2; return 0; }
    if (reg == CS35L41_REG_REVID) { *val = 0x000000B2U; return 0; }
    if (reg == CS35L41_REG_IRQ1_STATUS1) { *val = 0U; return 0; }
    return 0;
}
static void mock_amp_reset(void *vctx, uint8_t gpio, int high) {
    mock_amp_ctx_t *c = (mock_amp_ctx_t *)vctx;
    const dagu_amp_desc_t *t = dagu_cs35l41_topology();
    for (int i = 0; i < 4; i++) {
        if (t[i].rst_gpio == gpio && high) c->rst_seen[i]++;
    }
}

static void test_quad_cs35l41(void) {
    mock_amp_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    dagu_cs35l41_ops_t ops = { &ctx, mock_amp_write, mock_amp_read, mock_amp_reset, mock_delay };
    dagu_cs35l41_quad_state_t st;

    CHECK(dagu_cs35l41_boost_ipk_code(4000U) == 0x30U, "cs35l41 4000mA boost -> 0x30");
    CHECK(dagu_cs35l41_encode_vol_reg(0, 0) == 0U, "cs35l41 0 dB -> 0");
    CHECK(dagu_cs35l41_encode_vol_reg(0, 1) == (0x400U << 3), "cs35l41 mute -> 0x2000");

    uint8_t wire[8];
    dagu_cs35l41_pack_be32_write(wire, 0x00003808U, 0x00000030U);
    CHECK(wire[0] == 0x00 && wire[2] == 0x38 && wire[3] == 0x08 && wire[7] == 0x30, "cs35l41 BE32 wire encoding");

    CHECK(dagu_cs35l41_quad_init(&ops, &st, 48000U) == 0, "cs35l41 quad init brings up all 4 amps");
    CHECK(st.online_count == 4U, "cs35l41 4/4 online");
    for (int i = 0; i < 4; i++) {
        CHECK(ctx.rst_seen[i] == 1, "cs35l41 amp reset pulsed");
        CHECK(ctx.ipk[i] == 0x30U && ctx.hiz[i] == 3U, "cs35l41 amp boost=0x30 hiz=3");
    }
    CHECK(ctx.slot[0] == 0U && ctx.slot[1] == 1U && ctx.slot[2] == 1U && ctx.slot[3] == 0U,
          "cs35l41 TDM slots TL=L TR=R BR=R BL=L");

    CHECK(dagu_cs35l41_quad_set_volume(&ops, &st, -48, 0) == 0, "cs35l41 quad set volume -6 dB");
    CHECK(ctx.vol[0] == ctx.vol[3] && ctx.vol[0] == dagu_cs35l41_encode_vol_reg(-48, 0), "cs35l41 synchronized volume across all 4 amps");
}

/* ==================== 5. SM8250 TLMM + QUPv3 GENI Virtual Silicon Simulator ==================== */
typedef struct {
    /* Virtual TLMM register bank: 180 pins x 4 regs (CTL, IN_OUT, INTR_CFG, INTR_STATUS) */
    uint32_t tlmm_regs[SM8250_TLMM_PIN_COUNT][4];

    /* Virtual GENI SE state for I2C (SE11, SE9, SE3, SE1) & SPI (SE4) */
    uint32_t se_cmd;
    uint32_t se_tx_len;
    uint32_t se_rx_len;
    uint32_t se_irq;
    uint32_t se_spi_cpha;
    uint32_t se_spi_word_len;
    uint8_t  tx_buf[64];
    size_t   tx_pos;
    uint8_t  rx_buf[64];
    size_t   rx_len;
    size_t   rx_pos;
    int      aborts;

    /* Virtual slave devices attached to the GENI buses */
    uint8_t  ktz_regs[2][32];       /* SE11 (0) and SE9 (1) addr 0x11 */
    uint8_t  ktz_reg_ptr[2];
    uint32_t amp_regs[4][8];        /* 0=DEVID,1=REVID,2=IPK,3=SLOT,4=HIZ,5=VOL,6=PWR1,7=IRQ */
    uint32_t amp_reg_ptr[4];
    uint32_t hx_ahb_addr;
    uint32_t hx_icid;
} sim_sm8250_t;

static int sim_amp_index(uint64_t se_base, uint8_t addr) {
    if (se_base == DAGU_AUDIO_SE3_I2C_BASE && addr == DAGU_AMP_TL_ADDR) return 0;
    if (se_base == DAGU_AUDIO_SE3_I2C_BASE && addr == DAGU_AMP_TR_ADDR) return 1;
    if (se_base == DAGU_AUDIO_SE1_I2C_BASE && addr == DAGU_AMP_BR_ADDR) return 2;
    if (se_base == DAGU_AUDIO_SE1_I2C_BASE && addr == DAGU_AMP_BL_ADDR) return 3;
    return -1;
}

static int sim_amp_reg_slot(uint32_t reg) {
    switch (reg) {
        case CS35L41_REG_DEVID:            return 0;
        case CS35L41_REG_REVID:            return 1;
        case CS35L41_REG_BSTCVRT_PEAK_CUR: return 2;
        case CS35L41_REG_SP_FRAME_RX_SLOT: return 3;
        case CS35L41_REG_SP_HIZ_CTRL:      return 4;
        case CS35L41_REG_AMP_DIG_VOL_CTRL: return 5;
        case CS35L41_REG_PWRCTL1:          return 6;
        case CS35L41_REG_IRQ1_STATUS1:     return 7;
        default:                           return -1;
    }
}

static int sim_decode_tlmm(uint64_t phys, uint32_t *pin_out, uint32_t *reg_idx) {
    dagu_tlmm_tile_t tile = DAGU_TLMM_TILE_INVALID;
    uint64_t off = 0;
    if (phys >= DAGU_TLMM_WEST_BASE && phys < DAGU_TLMM_WEST_BASE + SM8250_TLMM_TILE_SIZE) {
        tile = DAGU_TLMM_TILE_WEST; off = phys - DAGU_TLMM_WEST_BASE;
    } else if (phys >= DAGU_TLMM_SOUTH_BASE && phys < DAGU_TLMM_SOUTH_BASE + SM8250_TLMM_TILE_SIZE) {
        tile = DAGU_TLMM_TILE_SOUTH; off = phys - DAGU_TLMM_SOUTH_BASE;
    } else if (phys >= DAGU_TLMM_NORTH_BASE && phys < DAGU_TLMM_NORTH_BASE + SM8250_TLMM_TILE_SIZE) {
        tile = DAGU_TLMM_TILE_NORTH; off = phys - DAGU_TLMM_NORTH_BASE;
    } else {
        return 0;
    }
    uint32_t pin = (uint32_t)(off / SM8250_TLMM_PIN_STRIDE);
    uint32_t r = (uint32_t)(off % SM8250_TLMM_PIN_STRIDE);
    if (pin >= SM8250_TLMM_PIN_COUNT || dagu_tlmm_pin_tile(pin) != tile || r > 0x0CU || (r & 3U)) return 0;
    *pin_out = pin;
    *reg_idx = r / 4U;
    return 1;
}

static void sim_geni_complete_tx(sim_sm8250_t *s, uint64_t se_base) {
    uint32_t op = (s->se_cmd >> GENI_M_OPCODE_SHIFT) & 0x1FU;
    if (se_base == DAGU_TOUCH_SPI_BASE) {
        memset(s->rx_buf, 0, sizeof(s->rx_buf));
        if (s->se_tx_len >= 6U && s->tx_buf[0] == HX_SPI_CMD_WRITE && s->tx_buf[1] == HX_REG_AHB_ADDR) {
            s->hx_ahb_addr = (uint32_t)s->tx_buf[2] | ((uint32_t)s->tx_buf[3] << 8)
                           | ((uint32_t)s->tx_buf[4] << 16) | ((uint32_t)s->tx_buf[5] << 24);
        } else if (s->se_tx_len >= 7U && s->tx_buf[0] == HX_SPI_CMD_READ && s->tx_buf[1] == HX_REG_AHB_RDATA) {
            uint32_t v = (s->hx_ahb_addr == HX_AHB_ICID_ADDR) ? s->hx_icid : 0U;
            s->rx_buf[3] = (uint8_t)(v & 0xFFU);
            s->rx_buf[4] = (uint8_t)((v >> 8) & 0xFFU);
            s->rx_buf[5] = (uint8_t)((v >> 16) & 0xFFU);
            s->rx_buf[6] = (uint8_t)((v >> 24) & 0xFFU);
        }
        s->rx_len = s->se_rx_len;
        s->rx_pos = 0;
        s->se_irq |= GENI_M_IRQ_CMD_DONE;
        return;
    }

    /* GENI I2C slave handling */
    uint8_t addr = (uint8_t)((s->se_cmd >> GENI_I2C_SLV_ADDR_SHIFT) & GENI_I2C_SLV_ADDR_MASK);
    if (op == GENI_I2C_OP_WRITE) {
        if ((se_base == DAGU_BL_A_I2C_BASE || se_base == DAGU_BL_B_I2C_BASE) && addr == DAGU_BL_I2C_ADDR) {
            int bi = (se_base == DAGU_BL_A_I2C_BASE) ? 0 : 1;
            s->ktz_reg_ptr[bi] = s->tx_buf[0] & 0x1FU;
            if (s->se_tx_len >= 2U) s->ktz_regs[bi][s->ktz_reg_ptr[bi]] = s->tx_buf[1];
            s->se_irq |= GENI_M_IRQ_CMD_DONE;
        } else {
            int ai = sim_amp_index(se_base, addr);
            if (ai >= 0 && s->se_tx_len >= 4U) {
                uint32_t reg = ((uint32_t)s->tx_buf[0] << 24) | ((uint32_t)s->tx_buf[1] << 16)
                             | ((uint32_t)s->tx_buf[2] << 8)  | (uint32_t)s->tx_buf[3];
                s->amp_reg_ptr[ai] = reg;
                if (s->se_tx_len >= 8U) {
                    int slot = sim_amp_reg_slot(reg);
                    if (slot >= 0) {
                        s->amp_regs[ai][slot] = ((uint32_t)s->tx_buf[4] << 24) | ((uint32_t)s->tx_buf[5] << 16)
                                              | ((uint32_t)s->tx_buf[6] << 8)  | (uint32_t)s->tx_buf[7];
                    }
                }
                s->se_irq |= GENI_M_IRQ_CMD_DONE;
            } else {
                s->se_irq |= GENI_M_IRQ_GP_1_NACK; /* Unmapped address -> NACK */
            }
        }
    }
}

static uint32_t sim_mmio_read32(void *vctx, uint64_t phys) {
    sim_sm8250_t *s = (sim_sm8250_t *)vctx;
    uint32_t pin = 0, ridx = 0;
    if (sim_decode_tlmm(phys, &pin, &ridx)) {
        return s->tlmm_regs[pin][ridx];
    }
    uint64_t se_base = phys & ~0xFFFULL;
    uint32_t off = (uint32_t)(phys & 0xFFFULL);
    if (off == GENI_REG_FW_REVISION_RO) {
        uint32_t proto = (se_base == DAGU_TOUCH_SPI_BASE) ? GENI_PROTO_SPI : GENI_PROTO_I2C;
        return (proto << GENI_FW_REV_PROTO_SHIFT) | 0x00020001U;
    }
    if (off == GENI_REG_HW_PARAM_0 || off == GENI_REG_HW_PARAM_1) return (16U << 16);
    if (off == GENI_REG_TX_FIFO_STATUS) return 0U;
    if (off == GENI_REG_RX_FIFO_STATUS) {
        if (s->rx_pos >= s->rx_len) return 0U;
        size_t rem = s->rx_len - s->rx_pos;
        uint32_t wc = (uint32_t)((rem + 3U) / 4U);
        uint32_t lv = (uint32_t)(rem % 4U);
        return wc | GENI_RX_LAST_BIT | ((lv & 7U) << GENI_RX_LAST_VALID_SHIFT);
    }
    if (off == GENI_REG_RX_FIFO) {
        uint32_t w = dagu_geni_pack_le32(s->rx_buf + s->rx_pos, s->rx_len - s->rx_pos);
        size_t step = (s->rx_len - s->rx_pos >= 4U) ? 4U : (s->rx_len - s->rx_pos);
        s->rx_pos += step;
        return w;
    }
    if (off == GENI_REG_M_IRQ_STATUS) return s->se_irq;
    return 0U;
}

static void sim_mmio_write32(void *vctx, uint64_t phys, uint32_t val) {
    sim_sm8250_t *s = (sim_sm8250_t *)vctx;
    uint32_t pin = 0, ridx = 0;
    if (sim_decode_tlmm(phys, &pin, &ridx)) {
        s->tlmm_regs[pin][ridx] = val;
        /* Mirror output bit to input bit when OE is set */
        if (ridx == 1U && (s->tlmm_regs[pin][0] & SM8250_TLMM_OE_BIT)) {
            if (val & SM8250_TLMM_GPIO_OUT_BIT) s->tlmm_regs[pin][1] |= SM8250_TLMM_GPIO_IN_BIT;
            else s->tlmm_regs[pin][1] &= ~SM8250_TLMM_GPIO_IN_BIT;
        }
        return;
    }
    uint64_t se_base = phys & ~0xFFFULL;
    uint32_t off = (uint32_t)(phys & 0xFFFULL);
    if (off == GENI_REG_M_IRQ_CLEAR) { s->se_irq &= ~val; return; }
    if (off == GENI_REG_M_CMD_CTRL) {
        if (val & (GENI_M_CMD_CANCEL_BIT | GENI_M_CMD_ABORT_BIT)) {
            s->aborts++;
            s->se_irq |= GENI_M_IRQ_CMD_CANCEL;
        }
        return;
    }
    if (off == GENI_SPI_CPHA_REG) { s->se_spi_cpha = val; return; }
    if (off == GENI_SPI_WORD_LEN) { s->se_spi_word_len = val; return; }
    if (off == GENI_I2C_TX_TRANS_LEN) { s->se_tx_len = val; return; }
    if (off == GENI_I2C_RX_TRANS_LEN) { s->se_rx_len = val; return; }
    if (off == GENI_REG_M_CMD0) {
        s->se_cmd = val;
        s->tx_pos = 0;
        s->rx_pos = 0;
        s->rx_len = 0;
        uint32_t op = (val >> GENI_M_OPCODE_SHIFT) & 0x1FU;
        if (se_base != DAGU_TOUCH_SPI_BASE && op == GENI_I2C_OP_READ) {
            uint8_t addr = (uint8_t)((val >> GENI_I2C_SLV_ADDR_SHIFT) & GENI_I2C_SLV_ADDR_MASK);
            if ((se_base == DAGU_BL_A_I2C_BASE || se_base == DAGU_BL_B_I2C_BASE) && addr == DAGU_BL_I2C_ADDR) {
                int bi = (se_base == DAGU_BL_A_I2C_BASE) ? 0 : 1;
                s->rx_buf[0] = s->ktz_regs[bi][s->ktz_reg_ptr[bi]];
                s->rx_len = s->se_rx_len;
                s->se_irq |= GENI_M_IRQ_CMD_DONE;
            } else {
                int ai = sim_amp_index(se_base, addr);
                if (ai >= 0) {
                    int slot = sim_amp_reg_slot(s->amp_reg_ptr[ai]);
                    uint32_t rv = (slot >= 0) ? s->amp_regs[ai][slot] : 0U;
                    s->rx_buf[0] = (uint8_t)((rv >> 24) & 0xFFU);
                    s->rx_buf[1] = (uint8_t)((rv >> 16) & 0xFFU);
                    s->rx_buf[2] = (uint8_t)((rv >> 8) & 0xFFU);
                    s->rx_buf[3] = (uint8_t)(rv & 0xFFU);
                    s->rx_len = s->se_rx_len;
                    s->se_irq |= GENI_M_IRQ_CMD_DONE;
                } else {
                    s->se_irq |= GENI_M_IRQ_GP_1_NACK;
                }
            }
        }
        return;
    }
    if (off == GENI_REG_TX_FIFO) {
        size_t take = (s->se_tx_len - s->tx_pos >= 4U) ? 4U : (s->se_tx_len - s->tx_pos);
        dagu_geni_unpack_le32(val, s->tx_buf + s->tx_pos, take);
        s->tx_pos += take;
        if (s->tx_pos >= s->se_tx_len) {
            sim_geni_complete_tx(s, se_base);
        }
    }
}

static void sim_delay_us(void *vctx, uint32_t us) { (void)vctx; (void)us; }

/* Glue callbacks connecting DaguTouchHimax / DaguBacklightKtz8866 / DaguAudioCs35l41 to DaguGeniBus + DaguTlmmSm8250 */
static int bus_hx_xfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len) {
    return dagu_geni_spi_xfer((const dagu_mmio_ops_t *)ctx, DAGU_TOUCH_SPI_BASE, tx, rx, len);
}
static void bus_hx_reset(void *ctx, int high) {
    (void)dagu_tlmm_config_gpio((const dagu_mmio_ops_t *)ctx, DAGU_TOUCH_RST_GPIO, 1, SM8250_TLMM_PULL_NONE, 2U);
    (void)dagu_tlmm_set_value((const dagu_mmio_ops_t *)ctx, DAGU_TOUCH_RST_GPIO, high);
}
static int bus_ktz_wr(void *ctx, dagu_bl_bus_t bus, uint8_t addr, uint8_t reg, uint8_t val) {
    uint64_t base = (bus == DAGU_BL_BUS_A_SE11) ? DAGU_BL_A_I2C_BASE : DAGU_BL_B_I2C_BASE;
    return dagu_geni_i2c_reg8_write((const dagu_mmio_ops_t *)ctx, base, addr, reg, val);
}
static int bus_ktz_rd(void *ctx, dagu_bl_bus_t bus, uint8_t addr, uint8_t reg, uint8_t *val) {
    uint64_t base = (bus == DAGU_BL_BUS_A_SE11) ? DAGU_BL_A_I2C_BASE : DAGU_BL_B_I2C_BASE;
    return dagu_geni_i2c_reg8_read((const dagu_mmio_ops_t *)ctx, base, addr, reg, val);
}
static void bus_ktz_hwen(void *ctx, int high) {
    (void)dagu_tlmm_config_gpio((const dagu_mmio_ops_t *)ctx, DAGU_BL_HWEN_GPIO, 1, SM8250_TLMM_PULL_NONE, 2U);
    (void)dagu_tlmm_set_value((const dagu_mmio_ops_t *)ctx, DAGU_BL_HWEN_GPIO, high);
}
static int bus_amp_wr(void *ctx, dagu_amp_bus_t bus, uint8_t addr, uint32_t reg, uint32_t val) {
    uint64_t base = (bus == DAGU_AMP_BUS_SE3) ? DAGU_AUDIO_SE3_I2C_BASE : DAGU_AUDIO_SE1_I2C_BASE;
    return dagu_geni_i2c_reg32be_write((const dagu_mmio_ops_t *)ctx, base, addr, reg, val);
}
static int bus_amp_rd(void *ctx, dagu_amp_bus_t bus, uint8_t addr, uint32_t reg, uint32_t *val) {
    uint64_t base = (bus == DAGU_AMP_BUS_SE3) ? DAGU_AUDIO_SE3_I2C_BASE : DAGU_AUDIO_SE1_I2C_BASE;
    return dagu_geni_i2c_reg32be_read((const dagu_mmio_ops_t *)ctx, base, addr, reg, val);
}
static void bus_amp_rst(void *ctx, uint8_t gpio, int high) {
    (void)dagu_tlmm_config_gpio((const dagu_mmio_ops_t *)ctx, gpio, 1, SM8250_TLMM_PULL_NONE, 2U);
    (void)dagu_tlmm_set_value((const dagu_mmio_ops_t *)ctx, gpio, high);
}

static void test_sm8250_tlmm_and_geni_bus(void) {
    /* Verify exact Linux pinctrl-sm8250.c tile ownership for key dagu pins */
    CHECK(dagu_tlmm_pin_tile(DAGU_AMP_BR_RST_GPIO) == DAGU_TLMM_TILE_NORTH &&
          dagu_tlmm_pin_phys(6U) == 0x0F906000ULL, "tlmm GPIO 6 (CS35L41 BR RST) -> NORTH 0x0F906000");
    CHECK(dagu_tlmm_pin_tile(DAGU_WIFI_WLAN_EN_GPIO) == DAGU_TLMM_TILE_NORTH &&
          dagu_tlmm_pin_phys(20U) == 0x0F914000ULL, "tlmm GPIO 20 (WLAN_EN) -> NORTH 0x0F914000");
    CHECK(dagu_tlmm_pin_tile(DAGU_TOUCH_IRQ_GPIO) == DAGU_TLMM_TILE_SOUTH &&
          dagu_tlmm_pin_phys(39U) == 0x0F527000ULL, "tlmm GPIO 39 (HX83121 IRQ) -> SOUTH 0x0F527000");
    CHECK(dagu_tlmm_pin_tile(DAGU_TOUCH_RST_GPIO) == DAGU_TLMM_TILE_NORTH &&
          dagu_tlmm_pin_phys(100U) == 0x0F964000ULL, "tlmm GPIO 100 (HX83121 RST) -> NORTH 0x0F964000");
    CHECK(dagu_tlmm_pin_tile(DAGU_BL_HWEN_GPIO) == DAGU_TLMM_TILE_WEST &&
          dagu_tlmm_pin_phys(139U) == 0x0F18B000ULL, "tlmm GPIO 139 (KTZ8866 HWEN) -> WEST 0x0F18B000");
    CHECK(dagu_tlmm_pin_tile(DAGU_AMP_TR_RST_GPIO) == DAGU_TLMM_TILE_WEST &&
          dagu_tlmm_pin_phys(144U) == 0x0F190000ULL, "tlmm GPIO 144 (CS35L41 TR RST) -> WEST 0x0F190000");
    CHECK(dagu_tlmm_pin_tile(180U) == DAGU_TLMM_TILE_INVALID &&
          dagu_tlmm_pin_phys(180U) == 0ULL, "tlmm rejects out-of-range GPIO 180");

    sim_sm8250_t sim;
    memset(&sim, 0, sizeof(sim));
    sim.hx_icid = 0x83121A02U;
    sim.ktz_regs[0][KTZ8866_REG_DEVICE_ID] = 0x11U;
    sim.ktz_regs[1][KTZ8866_REG_DEVICE_ID] = 0x11U;
    for (int i = 0; i < 4; i++) {
        sim.amp_regs[i][0] = CS35L41_DEVID_B2;
        sim.amp_regs[i][1] = 0x000000B2U;
    }
    dagu_mmio_ops_t mmio = { &sim, sim_mmio_read32, sim_mmio_write32, sim_delay_us };

    /* Test TLMM GPIO read/write & IRQ clear */
    CHECK(dagu_tlmm_pulse_reset(&mmio, DAGU_TOUCH_RST_GPIO, 1U, 1U) == 0, "tlmm pulse reset GPIO 100");
    CHECK(dagu_tlmm_get_value(&mmio, DAGU_TOUCH_RST_GPIO) == 1, "tlmm GPIO 100 driven high after reset");
    sim.tlmm_regs[DAGU_TOUCH_IRQ_GPIO][3] = 1U;
    CHECK(dagu_tlmm_read_irq_status(&mmio, DAGU_TOUCH_IRQ_GPIO) == 1, "tlmm GPIO 39 IRQ status pending");
    CHECK(dagu_tlmm_clear_irq_status(&mmio, DAGU_TOUCH_IRQ_GPIO) == 0 &&
          dagu_tlmm_read_irq_status(&mmio, DAGU_TOUCH_IRQ_GPIO) == 0, "tlmm GPIO 39 IRQ cleared");

    /* Test GENI SE protocol probe */
    dagu_geni_se_info_t se_info;
    CHECK(dagu_geni_probe_se(&mmio, DAGU_TOUCH_SPI_BASE, &se_info) == 0 && se_info.protocol == GENI_PROTO_SPI,
          "geni probe SE4 -> SPI protocol");
    CHECK(dagu_geni_probe_se(&mmio, DAGU_BL_A_I2C_BASE, &se_info) == 0 && se_info.protocol == GENI_PROTO_I2C,
          "geni probe SE11 -> I2C protocol");

    /* Test GENI I2C NACK error detection + cancel abort */
    uint8_t dummy = 0;
    CHECK(dagu_geni_i2c_reg8_read(&mmio, DAGU_BL_A_I2C_BASE, 0x77U, 0x00U, &dummy) == -10 && sim.aborts == 1,
          "geni I2C detects NACK (-10) and aborts cleanly");

    /* End-to-end: Himax HX83121 on top of DaguGeniBus SPI + DaguTlmmSm8250 */
    CHECK(dagu_geni_spi_configure(&mmio, DAGU_TOUCH_SPI_BASE, DAGU_TOUCH_SPI_CS, DAGU_TOUCH_SPI_CPHA, 0, 8U) == 0,
          "geni SPI SE4 configured (CS=0, CPHA=1, 8-bit)");
    CHECK(sim.se_spi_cpha == GENI_SPI_CPHA_BIT && sim.se_spi_word_len == 4U, "geni SPI CPHA=1 word_len=8-4");
    dagu_hx_spi_ops_t hx_ops = { &mmio, bus_hx_xfer, bus_hx_reset, mock_delay };
    uint32_t icid = 0;
    CHECK(dagu_hx_probe(&hx_ops, &icid) == 0 && icid == 0x83121A02U, "E2E Himax HX83121 probe over GENI SPI + TLMM");

    /* End-to-end: Dual KTZ8866 on top of DaguGeniBus I2C + DaguTlmmSm8250 */
    dagu_ktz_i2c_ops_t ktz_ops = { &mmio, bus_ktz_wr, bus_ktz_rd, bus_ktz_hwen, mock_delay };
    dagu_ktz_state_t ktz_st;
    CHECK(dagu_ktz_init(&ktz_ops, &ktz_st, 1500U) == 0 &&
          dagu_tlmm_get_value(&mmio, DAGU_BL_HWEN_GPIO) == 1 &&
          sim.ktz_regs[0][KTZ8866_REG_BL_BRT_MSB] == (1500U >> 3) &&
          sim.ktz_regs[1][KTZ8866_REG_BL_BRT_MSB] == (1500U >> 3),
          "E2E Dual KTZ8866 init over GENI I2C SE11/SE9 + TLMM GPIO 139");

    /* End-to-end: Quad CS35L41 on top of DaguGeniBus I2C (32-bit BE) + DaguTlmmSm8250 */
    dagu_cs35l41_ops_t amp_ops = { &mmio, bus_amp_wr, bus_amp_rd, bus_amp_rst, mock_delay };
    dagu_cs35l41_quad_state_t amp_st;
    CHECK(dagu_cs35l41_quad_init(&amp_ops, &amp_st, 48000U) == 0 && amp_st.online_count == 4U &&
          sim.amp_regs[0][2] == 0x30U && sim.amp_regs[3][2] == 0x30U &&
          dagu_tlmm_get_value(&mmio, DAGU_AMP_TL_RST_GPIO) == 1 &&
          dagu_tlmm_get_value(&mmio, DAGU_AMP_TR_RST_GPIO) == 1 &&
          dagu_tlmm_get_value(&mmio, DAGU_AMP_BR_RST_GPIO) == 1 &&
          dagu_tlmm_get_value(&mmio, DAGU_AMP_BL_RST_GPIO) == 1,
          "E2E Quad CS35L41 init over GENI I2C SE3/SE1 + 4 TLMM reset GPIOs");
}

/* ==================== 6. Adreno 650 GPU / GMU / Metal Bring-Up Tests ==================== */
typedef struct {
    int stage_order[7];
    int steps;
    uint32_t gpu_sids[4];
    uint32_t gmu_sids[2];
    uint8_t  perf_idx;
    uint32_t published_chip;
    int      fail_at_step;
} mock_gpu_ctx_t;

static int mock_gpu_cx(void *v) {
    mock_gpu_ctx_t *c = (mock_gpu_ctx_t *)v;
    c->stage_order[c->steps++] = 1;
    return c->fail_at_step == 1 ? -101 : 0;
}
static int mock_gpu_gmu_smmu(void *v, const uint32_t *sids, size_t n) {
    mock_gpu_ctx_t *c = (mock_gpu_ctx_t *)v;
    c->stage_order[c->steps++] = 2;
    if (n == 2U) { c->gmu_sids[0] = sids[0]; c->gmu_sids[1] = sids[1]; }
    return c->fail_at_step == 2 ? -102 : 0;
}
static int mock_gpu_gmu_start(void *v, const uint8_t *fw, size_t n) {
    mock_gpu_ctx_t *c = (mock_gpu_ctx_t *)v;
    (void)fw; (void)n;
    c->stage_order[c->steps++] = 3;
    return c->fail_at_step == 3 ? -103 : 0;
}
static int mock_gpu_gx(void *v, uint8_t perf) {
    mock_gpu_ctx_t *c = (mock_gpu_ctx_t *)v;
    c->stage_order[c->steps++] = 4;
    c->perf_idx = perf;
    return c->fail_at_step == 4 ? -104 : 0;
}
static int mock_gpu_smmu(void *v, const uint32_t *sids, size_t n) {
    mock_gpu_ctx_t *c = (mock_gpu_ctx_t *)v;
    c->stage_order[c->steps++] = 5;
    if (n == 4U) memcpy(c->gpu_sids, sids, sizeof(c->gpu_sids));
    return c->fail_at_step == 5 ? -105 : 0;
}
static int mock_gpu_sqe(void *v, const uint8_t *fw, size_t n) {
    mock_gpu_ctx_t *c = (mock_gpu_ctx_t *)v;
    (void)fw; (void)n;
    c->stage_order[c->steps++] = 6;
    return c->fail_at_step == 6 ? -106 : 0;
}
static int mock_gpu_publish(void *v, uint32_t chip_id) {
    mock_gpu_ctx_t *c = (mock_gpu_ctx_t *)v;
    c->stage_order[c->steps++] = 7;
    c->published_chip = chip_id;
    return c->fail_at_step == 7 ? -107 : 0;
}

static void test_adreno650_gpu(void) {
    static uint8_t sqe[DAGU_A650_SQE_MIN_BYTES];
    static uint8_t gmu[DAGU_A650_GMU_MIN_BYTES];
    static uint8_t zap[128];
    memset(sqe, 0, sizeof(sqe));
    memset(gmu, 0, sizeof(gmu));
    memset(zap, 0, sizeof(zap));
    sqe[0] = 0x10; sqe[1] = 0x06; sqe[2] = 0x05; sqe[3] = 0x01; /* non-zero SQE ucode version */
    zap[0] = 0x7F; zap[1] = 'E'; zap[2] = 'L'; zap[3] = 'F';

    dagu_gpu_fw_bundle_t fw = { sqe, sizeof(sqe), gmu, sizeof(gmu), zap, sizeof(zap) };
    uint32_t sqe_ver = 0;
    CHECK(dagu_gpu_validate_firmware(&fw, &sqe_ver) == 0 && sqe_ver == 0x01050610U, "a650 valid SQE/GMU/ZAP passes");

    zap[0] = 0x00;
    CHECK(dagu_gpu_validate_firmware(&fw, &sqe_ver) == -6, "a650 rejects corrupt ZAP ELF magic");
    zap[0] = 0x7F;

    mock_gpu_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    dagu_gpu_ops_t ops = {
        &ctx, mock_gpu_cx, mock_gpu_gmu_smmu, mock_gpu_gmu_start,
        mock_gpu_gx, mock_gpu_smmu, mock_gpu_sqe, mock_gpu_publish
    };
    dagu_gpu_bringup_result_t res;
    CHECK(dagu_gpu_run_bringup(&ops, &fw, 7U, &res) == 0, "a650 7-stage bringup succeeds");
    CHECK(res.stage_reached == DAGU_GPU_STAGE_READY && res.metal_published == 1U, "a650 reached READY + Metal published");
    CHECK(res.initial_freq_mhz == 670U && ctx.perf_idx == 7U, "a650 SM8250-AC turbo OPP = 670 MHz");
    CHECK(ctx.published_chip == DAGU_GPU_CHIP_ID, "a650 published chip_id 0x06050002");
    CHECK(ctx.gmu_sids[0] == 0x005U && ctx.gmu_sids[1] == 0x405U, "a650 GMU SMMU streams {5, 0x405}");
    CHECK(ctx.gpu_sids[0] == 0x000U && ctx.gpu_sids[1] == 0x001U &&
          ctx.gpu_sids[2] == 0x400U && ctx.gpu_sids[3] == 0x401U, "a650 GPU SMMU streams {0, 1, 0x400, 0x401}");
    CHECK(ctx.steps == 7 && ctx.stage_order[0] == 1 && ctx.stage_order[6] == 7, "a650 strict 7-stage ordering");

    /* Fail-stop check: GMU cold-start failure must halt before GX power & Metal publish */
    memset(&ctx, 0, sizeof(ctx));
    ctx.fail_at_step = 3;
    CHECK(dagu_gpu_run_bringup(&ops, &fw, 1U, &res) == -103 &&
          res.stage_reached == DAGU_GPU_STAGE_GMU_START &&
          res.metal_published == 0U && ctx.steps == 3,
          "a650 halts cleanly on GMU failure without publishing Metal");
}

/* ==================== 7. HX83121 HID Multi-Touch + KTZ8866 Glitch-Free Handover ==================== */
static void test_touch_hid_and_backlight_handover(void) {
    /* Orientation transforms for (100, 200) on 1600x2560 native panel */
    uint16_t ox = 0, oy = 0;
    dagu_hx_transform_coords(DAGU_HX_ROT_0, 100U, 200U, &ox, &oy);
    CHECK(ox == 100U && oy == 200U, "hid rot 0 deg");
    dagu_hx_transform_coords(DAGU_HX_ROT_90, 100U, 200U, &ox, &oy);
    CHECK(ox == 200U && oy == (1599U - 100U), "hid rot 90 deg landscape");
    dagu_hx_transform_coords(DAGU_HX_ROT_180, 100U, 200U, &ox, &oy);
    CHECK(ox == (1599U - 100U) && oy == (2559U - 200U), "hid rot 180 deg");
    dagu_hx_transform_coords(DAGU_HX_ROT_270, 100U, 200U, &ox, &oy);
    CHECK(ox == (2559U - 200U) && oy == 100U, "hid rot 270 deg landscape");

    /* Multi-touch lifecycle: 2 fingers down -> 1 lifts off -> palm rejects remaining finger */
    dagu_hx_hid_state_t hst;
    memset(&hst, 0, sizeof(hst));
    hst.orientation = DAGU_HX_ROT_90;

    dagu_hx_frame_t f1;
    memset(&f1, 0, sizeof(f1));
    f1.checksum_ok = 1U;
    f1.count = 2U;
    f1.contacts[0].active = 1U; f1.contacts[0].x = 100U; f1.contacts[0].y = 200U;
    f1.contacts[1].active = 1U; f1.contacts[1].x = 500U; f1.contacts[1].y = 1000U;

    uint8_t rep[DAGU_HX_HID_REPORT_BYTES];
    CHECK(dagu_hx_build_hid_report(&hst, &f1, rep) == DAGU_HX_HID_REPORT_BYTES, "hid report length 62B");
    CHECK(rep[0] == DAGU_HX_HID_REPORT_ID && rep[1] == 2U, "hid report id=1 count=2");
    CHECK(rep[2] == 0x03U && rep[3] == 0U && ((uint16_t)rep[4] | ((uint16_t)rep[5] << 8)) == 200U, "hid slot 0 tip+rot90");
    CHECK(hst.prev_active_mask == 0x0003U, "hid active mask 0b11");

    /* Finger 1 lifts off, Finger 0 remains */
    f1.contacts[1].active = 0U;
    f1.count = 1U;
    CHECK(dagu_hx_build_hid_report(&hst, &f1, rep) == DAGU_HX_HID_REPORT_BYTES && rep[1] == 1U, "hid lift-off count=1");
    CHECK(rep[2] == 0x03U && rep[8] == 0x00U && rep[9] == 1U, "hid slot 1 explicit lift-off flags=0 id=1");

    /* Palm event must clear remaining active contact cleanly */
    f1.palm = 1U;
    CHECK(dagu_hx_build_hid_report(&hst, &f1, rep) == DAGU_HX_HID_REPORT_BYTES &&
          rep[1] == 0U && rep[2] == 0x00U && hst.prev_active_mask == 0U && hst.palm_suppressed == 1U,
          "hid palm suppresses all contacts without stuck touches");

    /* KTZ8866 glitch-free UEFI handover: UEFI left A=1200, B=1180 (slight drift), both enabled */
    mock_ktz_ctx_t kctx;
    memset(&kctx, 0, sizeof(kctx));
    kctx.lsb_before_msb_ok = 1;
    kctx.regs[0][KTZ8866_REG_DEVICE_ID] = 0x11U;
    kctx.regs[1][KTZ8866_REG_DEVICE_ID] = 0x11U;
    kctx.regs[0][KTZ8866_REG_BL_BRT_LSB] = (uint8_t)(1200U & 7U);
    kctx.regs[0][KTZ8866_REG_BL_BRT_MSB] = (uint8_t)(1200U >> 3);
    kctx.regs[0][KTZ8866_REG_BL_EN]      = KTZ8866_BL_EN_ALL_CH;
    kctx.regs[1][KTZ8866_REG_BL_BRT_LSB] = (uint8_t)(1180U & 7U);
    kctx.regs[1][KTZ8866_REG_BL_BRT_MSB] = (uint8_t)(1180U >> 3);
    kctx.regs[1][KTZ8866_REG_BL_EN]      = KTZ8866_BL_EN_ALL_CH;
    dagu_ktz_i2c_ops_t kops = { &kctx, mock_ktz_write, mock_ktz_read, mock_ktz_hwen, mock_delay };
    dagu_ktz_state_t kst;

    CHECK(dagu_ktz_handover_from_uefi(&kops, &kst, 800U) == 0, "ktz8866 glitch-free UEFI handover passes");
    CHECK(kst.level == 1200U && kst.enabled == 1U, "ktz8866 handover preserved UEFI level 1200");
    CHECK(kctx.regs[1][KTZ8866_REG_BL_BRT_MSB] == (1200U >> 3) &&
          kctx.regs[1][KTZ8866_REG_BL_BRT_LSB] == (1200U & 7U), "ktz8866 handover reconciled B to match A");
    CHECK(dagu_ktz_has_critical_fault(&kst) == 0, "ktz8866 no critical faults");

    /* Smooth ramp from 1200 -> 1800 in 6 steps */
    CHECK(dagu_ktz_ramp_to_level(&kops, &kst, 1800U, 6U, 1U) == 0 && kst.level == 1800U && kctx.lsb_before_msb_ok == 1,
          "ktz8866 smooth ramp 1200->1800 preserves LSB-before-MSB");

    /* Critical fault detection (OVP on IC B) */
    kst.flags_b = KTZ8866_FLAG_OVP;
    CHECK(dagu_ktz_has_critical_fault(&kst) == 1, "ktz8866 detects OVP critical fault");
}

/* ==================== 8. QCA6390 Firmware Validation & BT TLV Downloader Tests ==================== */
static void test_qca6390_fw_and_tlv(void) {
    static uint8_t amss[128];
    static uint8_t m3[128];
    static uint8_t board2[64];
    memset(amss, 0, sizeof(amss));
    memset(m3, 0, sizeof(m3));
    memset(board2, 0, sizeof(board2));
    amss[0] = 0x7F; amss[1] = 'E'; amss[2] = 'L'; amss[3] = 'F';
    m3[0]   = 0x7F; m3[1]   = 'E'; m3[2]   = 'L'; m3[3]   = 'F';
    memcpy(board2, "QCA-ATH11K-BOARD", 16U);

    dagu_qca_wifi_fw_t wfw = { amss, sizeof(amss), m3, sizeof(m3), board2, sizeof(board2) };
    CHECK(dagu_qca_wifi_validate_fw(&wfw) == 0, "qca6390 valid amss/m3/board-2 passes");
    board2[0] = 'X';
    CHECK(dagu_qca_wifi_validate_fw(&wfw) == -4, "qca6390 rejects bad board-2 magic");

    /* Construct a 520-byte rampatch TLV (header 4B + 516B payload -> 3 EDL chunks: 245 + 245 + 30) */
    static uint8_t tlv[520];
    memset(tlv, 0xA5, sizeof(tlv));
    tlv[0] = QCA_TLV_TYPE_RAMPATCH;
    uint32_t dlen = 516U;
    tlv[1] = (uint8_t)(dlen & 0xFFU);
    tlv[2] = (uint8_t)((dlen >> 8) & 0xFFU);
    tlv[3] = (uint8_t)((dlen >> 16) & 0xFFU);

    dagu_qca_tlv_header_t hdr;
    CHECK(dagu_qca_bt_parse_tlv_header(tlv, sizeof(tlv), &hdr) == 0 &&
          hdr.type == QCA_TLV_TYPE_RAMPATCH && hdr.data_length == 516U,
          "qca6390 BT TLV header parse 516B rampatch");

    mock_qca_ctx_t qctx;
    memset(&qctx, 0, sizeof(qctx));
    dagu_qca_bt_ops_t bops = {
        &qctx, mock_qca_rail, mock_qca_bt_rst, mock_qca_sw_ctrl, mock_delay,
        mock_qca_set_baud, mock_qca_uart_tx, mock_qca_uart_rx
    };
    uint32_t chunks = 0;
    CHECK(dagu_qca_bt_download_tlv(&bops, tlv, sizeof(tlv), &chunks) == 0 && chunks == 3U,
          "qca6390 BT TLV streams 520B in exactly 3 EDL segments");

    static const uint8_t kResetOk[7]  = { 0x04, 0x0E, 0x04, 0x01, 0x03, 0x0C, 0x00 };
    static const uint8_t kResetErr[7] = { 0x04, 0x0E, 0x04, 0x01, 0x03, 0x0C, 0x01 };
    CHECK(dagu_qca_bt_verify_hci_reset_evt(kResetOk, sizeof(kResetOk)) == 1, "qca6390 HCI_Reset OK event");
    CHECK(dagu_qca_bt_verify_hci_reset_evt(kResetErr, sizeof(kResetErr)) == 0, "qca6390 HCI_Reset error rejected");
}

/* ==================== 9. Quad CS35L41 Stereo Rotation & Fault Protection Tests ==================== */
static uint32_t g_inject_amp_irq = 0U;
static int mock_amp_read_fault(void *vctx, dagu_amp_bus_t bus, uint8_t addr, uint32_t reg, uint32_t *val) {
    int rc = mock_amp_read(vctx, bus, addr, reg, val);
    if (rc == 0 && reg == CS35L41_REG_IRQ1_STATUS1 && bus == DAGU_AMP_BUS_SE3 && addr == DAGU_AMP_TL_ADDR) {
        *val = g_inject_amp_irq;
    }
    return rc;
}

static void test_quad_cs35l41_rotation_and_protection(void) {
    mock_amp_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    g_inject_amp_irq = 0U;
    dagu_cs35l41_ops_t ops = { &ctx, mock_amp_write, mock_amp_read_fault, mock_amp_reset, mock_delay };
    dagu_cs35l41_quad_state_t st;

    CHECK(dagu_cs35l41_quad_init(&ops, &st, 48000U) == 0, "cs35l41 init for rotation test");

    /* Rotate to 90 deg landscape -> BL/BR Left (0), TL/TR Right (1) */
    CHECK(dagu_cs35l41_quad_set_orientation(&ops, &st, DAGU_AUDIO_ROT_90) == 0 &&
          ctx.slot[0] == 1U && ctx.slot[1] == 1U && ctx.slot[2] == 0U && ctx.slot[3] == 0U,
          "cs35l41 rot 90 landscape: TL/TR=R, BR/BL=L");

    /* Rotate to 270 deg landscape -> TL/TR Left (0), BL/BR Right (1) */
    CHECK(dagu_cs35l41_quad_set_orientation(&ops, &st, DAGU_AUDIO_ROT_270) == 0 &&
          ctx.slot[0] == 0U && ctx.slot[1] == 0U && ctx.slot[2] == 1U && ctx.slot[3] == 1U,
          "cs35l41 rot 270 landscape: TL/TR=L, BR/BL=R");

    /* Healthy status -> 0 faults, remains unmuted */
    CHECK(dagu_cs35l41_quad_check_faults(&ops, &st) == 0U && st.amps[0].muted == 0U,
          "cs35l41 healthy fault poll keeps audio active");

    /* Inject fatal speaker short on TL -> must report fault AND emergency-mute all 4 amps */
    g_inject_amp_irq = CS35L41_IRQ_AMP_SHORT;
    CHECK(dagu_cs35l41_quad_check_faults(&ops, &st) == CS35L41_IRQ_AMP_SHORT,
          "cs35l41 detects TL speaker short fault");
    CHECK(st.amps[0].muted == 1U && st.amps[1].muted == 1U && st.amps[2].muted == 1U && st.amps[3].muted == 1U &&
          ctx.vol[0] == (CS35L41_VOL_MUTE_CODE << CS35L41_VOL_SHIFT),
          "cs35l41 emergency-mutes all 4 amps on fatal speaker fault");
}

/* ==================== 10. Performance Scheduler, EPSS LUT Cache & GPU Freq-Aware Busy Tests ==================== */
typedef struct {
    uint32_t lut[3][6];
    uint32_t perf_state[3];
    uint32_t lut_reads;
    uint32_t perf_writes;
} mock_epss_ctx_t;

static uint32_t mock_epss_r32(void *vctx, uint64_t phys) {
    mock_epss_ctx_t *c = (mock_epss_ctx_t *)vctx;
    static const uint64_t bases[3] = { DAGU_EPSS_SILVER_BASE, DAGU_EPSS_GOLD_BASE, DAGU_EPSS_PRIME_BASE };
    for (int d = 0; d < 3; d++) {
        if (phys >= bases[d] && phys < bases[d] + DAGU_EPSS_DOMAIN_SIZE) {
            uint32_t off = (uint32_t)(phys - bases[d]);
            if (off >= SM8250_EPSS_REG_FREQ_LUT && off < SM8250_EPSS_REG_FREQ_LUT + 40U * 4U) {
                uint32_t idx = (off - SM8250_EPSS_REG_FREQ_LUT) / 4U;
                c->lut_reads++;
                return (idx < 6U) ? c->lut[d][idx] : 0U;
            }
        }
    }
    return 0U;
}

static void mock_epss_w32(void *vctx, uint64_t phys, uint32_t val) {
    mock_epss_ctx_t *c = (mock_epss_ctx_t *)vctx;
    static const uint64_t bases[3] = { DAGU_EPSS_SILVER_BASE, DAGU_EPSS_GOLD_BASE, DAGU_EPSS_PRIME_BASE };
    for (int d = 0; d < 3; d++) {
        if (phys == bases[d] + SM8250_EPSS_REG_PERF_STATE) {
            c->perf_state[d] = val;
            c->perf_writes++;
            return;
        }
    }
}

static void test_perf_scheduler_and_lut_cache(void) {
    mock_epss_ctx_t ctx = {
        .lut = {
            { 16U, 36U, 56U, 72U, 84U, 94U },
            { 37U, 55U, 77U, 94U, 110U, 126U },
            { 44U, 67U, 91U, 116U, 143U, 166U },
        },
        .perf_state = { 0, 0, 0 },
        .lut_reads = 0,
        .perf_writes = 0,
    };
    dagu_mmio_ops_t mmio = { &ctx, mock_epss_r32, mock_epss_w32, NULL };
    dagu_epss_lut_cache_t cache;
    dagu_epss_lut_cache_init(&cache);
    dagu_cpu_sched_t sched;
    dagu_cpu_sched_init(&sched);

    /* First apply: populates all 3 cluster LUTs once and writes all 3 PERF_STATE regs */
    dagu_cpu_sched_tick(&sched, 1000000ULL, 80U, 95U, 95U, 50000);
    CHECK(dagu_cpu_sched_apply_hw_cached(&mmio, &cache, &sched, NULL, NULL, NULL) == 0,
          "EPSS cached apply succeeds on cold LUT");
    uint32_t cold_lut_reads = ctx.lut_reads;
    CHECK(cold_lut_reads == 21U && ctx.perf_writes == 3U && ctx.perf_state[1] == 5U && ctx.perf_state[2] == 5U,
          "EPSS cold apply read LUT once (3x7) and wrote Gold=5/Prime=5");

    /* 10 repeated steady-state ticks: ZERO extra LUT MMIO reads and ZERO redundant PERF_STATE writes */
    for (int i = 0; i < 10; i++) {
        CHECK(dagu_cpu_sched_apply_hw_cached(&mmio, &cache, &sched, NULL, NULL, NULL) == 0,
              "EPSS cached steady tick succeeds");
    }
    CHECK(ctx.lut_reads == cold_lut_reads && ctx.perf_writes == 3U && cache.perf_state_skipped == 30U,
          "EPSS LUT cache eliminated all repeat LUT MMIO reads and skipped 30 unchanged PERF_STATE writes");

    /* Real CPU load tracker: instant ramp-up on pure CPU burst, smooth decay on idle */
    dagu_cpu_load_tracker_t tr;
    dagu_cpu_load_tracker_init(&tr);
    uint64_t a0[3] = { 100, 100, 100 }, t0[3] = { 1000, 1000, 1000 };
    uint64_t a1[3] = { 190, 200, 195 }, t1[3] = { 1100, 1100, 1100 }; /* 90%, 100%, 95% burst */
    uint64_t a2[3] = { 190, 200, 195 }, t2[3] = { 1200, 1200, 1200 }; /* 0% idle next tick */
    uint32_t u[3] = { 0, 0, 0 };
    dagu_cpu_load_tracker_sample(&tr, a0, t0, u);
    dagu_cpu_load_tracker_sample(&tr, a1, t1, u);
    CHECK(u[0] == 90U && u[1] == 100U && u[2] == 95U, "CPU load tracker ramps instantly on pure-CPU burst");
    dagu_cpu_load_tracker_sample(&tr, a2, t2, u);
    CHECK(u[1] == 75U && u[2] == 71U, "CPU load tracker applies gentle 3/4 EWMA decay");

    /* Frequency-aware GPU busy_us: at 305 MHz, 4,880,000 cycles in 16,000 us = 16,000 us (100% busy!),
     * whereas old fixed /500 would under-report as 9,760 us (61%). */
    CHECK(dagu_gpu_cycles_to_busy_us(4880000U, 305U, 16000U) == 16000U,
          "GPU busy_us at 305 MHz reports true 100% saturation (16000 us)");
    CHECK(dagu_gpu_cycles_to_busy_us(5360000U, 670U, 16000U) == 8000U,
          "GPU busy_us at 670 MHz reports exact 50% busy (8000 us)");
}

int main(void) {
    test_himax_touch();
    test_dual_ktz8866();
    test_qca6390_wireless();
    test_quad_cs35l41();
    test_sm8250_tlmm_and_geni_bus();
    test_adreno650_gpu();
    test_touch_hid_and_backlight_handover();
    test_qca6390_fw_and_tlv();
    test_quad_cs35l41_rotation_and_protection();
    test_perf_scheduler_and_lut_cache();

    printf("DaguDriversSelfTest: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}

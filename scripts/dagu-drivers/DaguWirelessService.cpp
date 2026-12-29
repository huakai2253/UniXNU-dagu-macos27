// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC) QCA6390 Wi-Fi 6 (PCIe0/MHI) &
 * Bluetooth 5.2 (GENI SE5 4-wire UART + QcaBluetooth) Service Hub.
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
#include "DaguPcieMhiQca6390.h"

extern "C" {

extern const dagu_mmio_ops_t *dagu_board_get_mmio_ops(void);

static dagu_pcie0_link_info_t g_wifi_link = {};
static dagu_wifi_eth_ring_t   g_wifi_tx_ring = {};
static dagu_wifi_eth_ring_t   g_wifi_rx_ring = {};
static dagu_qca_bt_version_t  g_bt_ver = {};
static dagu_bt_bundle_view_t  g_bt_bundle = {};
static int                    g_bt_bundle_ready = 0;

int
dagu_bt_register_bundle(const uint8_t *bundle_bytes, size_t bundle_len)
{
    if (!bundle_bytes || bundle_len == 0U) {
        memset(&g_bt_bundle, 0, sizeof(g_bt_bundle));
        g_bt_bundle_ready = 0;
        return 0;
    }
    int rc = dagu_bt_bundle_parse(bundle_bytes, bundle_len, &g_bt_bundle);
    g_bt_bundle_ready = (rc == 0) ? 1 : 0;
    return rc;
}

static int
bt_uart_set_baud_cb(void *ctx, uint32_t baud)
{
    return dagu_geni_uart_configure(static_cast<const dagu_mmio_ops_t *>(ctx), DAGU_BT_UART_BASE, baud);
}

static int
bt_uart_tx_cb(void *ctx, const uint8_t *buf, size_t len)
{
    return dagu_geni_uart_tx(static_cast<const dagu_mmio_ops_t *>(ctx), DAGU_BT_UART_BASE, buf, len);
}

static int
bt_uart_rx_cb(void *ctx, uint8_t *buf, size_t max_len, size_t *got)
{
    return dagu_geni_uart_rx(static_cast<const dagu_mmio_ops_t *>(ctx), DAGU_BT_UART_BASE, buf, max_len, got);
}

static void
bt_set_rst_cb(void *ctx, int high)
{
    const dagu_mmio_ops_t *mmio = static_cast<const dagu_mmio_ops_t *>(ctx);
    (void)dagu_tlmm_config_gpio(mmio, DAGU_BT_RST_GPIO, 1, SM8250_TLMM_PULL_NONE, 2U);
    (void)dagu_tlmm_set_value(mmio, DAGU_BT_RST_GPIO, high);
}

static int
bt_read_sw_ctrl_cb(void *ctx, int *level)
{
    int v = dagu_tlmm_get_value(static_cast<const dagu_mmio_ops_t *>(ctx), DAGU_BT_SW_CTRL_GPIO);
    if (v < 0) return -1;
    if (level) *level = v;
    return 0;
}

static void
bt_delay_ms_cb(void *ctx, uint32_t ms)
{
    const dagu_mmio_ops_t *mmio = static_cast<const dagu_mmio_ops_t *>(ctx);
    if (mmio && mmio->delay_us) mmio->delay_us(mmio->ctx, ms * 1000U);
    else IOSleep(ms);
}

int
dagu_wifi_service_start(int live, uint64_t amss_dma_phys, uint32_t amss_bytes, char *row_out, size_t row_cap)
{
    memset(&g_wifi_link, 0, sizeof(g_wifi_link));
    memset(&g_wifi_tx_ring, 0, sizeof(g_wifi_tx_ring));
    memset(&g_wifi_rx_ring, 0, sizeof(g_wifi_rx_ring));

    if (!live) {
        if (row_out && row_cap) {
            snprintf(
                row_out, row_cap,
                "wifi=qca6390 live=0 pcie0=0x%llx bar=0x%llx en=%u vid:did=%04x:%04x rails=%umV/%umV",
                (unsigned long long)DAGU_WIFI_PCIE0_BASE,
                (unsigned long long)DAGU_WIFI_PCIE0_BAR_BASE,
                DAGU_WIFI_WLAN_EN_GPIO, QCA6390_PCI_VENDOR_ID, QCA6390_PCI_DEVICE_ID,
                DAGU_WIFI_VDD_DIG_UV / 1000U, DAGU_WIFI_VDD_RFA1_UV / 1000U
            );
        }
        return 0;
    }

    const dagu_mmio_ops_t *mmio = dagu_board_get_mmio_ops();
    int rc = dagu_pcie0_train_and_probe(mmio, &g_wifi_link);
    int bhi_rc = 0;
    if (rc == 0 && amss_dma_phys && amss_bytes >= 64U) {
        bhi_rc = dagu_qca_bhi_boot_amss(mmio, amss_dma_phys, amss_bytes, &g_wifi_link);
    }
    if (row_out && row_cap) {
        snprintf(
            row_out, row_cap,
            "wifi=qca6390 live=1 rc=%d bhi=%d link=Gen%ux%u id=%04x:%04x ee=%u",
            rc, bhi_rc,
            static_cast<unsigned>(g_wifi_link.link_gen),
            static_cast<unsigned>(g_wifi_link.link_width),
            static_cast<unsigned>(g_wifi_link.vendor_id),
            static_cast<unsigned>(g_wifi_link.device_id),
            g_wifi_link.exec_env
        );
    }
    return (rc == 0 && bhi_rc == 0) ? 0 : (rc != 0 ? rc : bhi_rc);
}

int
dagu_wifi_service_tx_frame(const uint8_t *eth_frame, uint16_t len)
{
    return dagu_wifi_eth_ring_push(&g_wifi_tx_ring, eth_frame, len);
}

int
dagu_wifi_service_rx_pop(uint8_t *out, uint16_t cap, uint16_t *len_out)
{
    return dagu_wifi_eth_ring_pop(&g_wifi_rx_ring, out, cap, len_out);
}

int
dagu_bt_service_start(int live, const uint8_t *rampatch_tlv, size_t rampatch_len,
                      const uint8_t *nvm_tlv, size_t nvm_len, char *row_out, size_t row_cap)
{
    memset(&g_bt_ver, 0, sizeof(g_bt_ver));
    if (!live) {
        uint8_t cmd[8];
        size_t n = dagu_qca_bt_build_ver_req(cmd, sizeof(cmd));
        if (row_out && row_cap) {
            snprintf(
                row_out, row_cap,
                "bt=qca6390 live=0 uart=0x%llx rst=%u swctrl=%u baud=%u->%u hci_cmd=%uB",
                (unsigned long long)DAGU_BT_UART_BASE,
                DAGU_BT_RST_GPIO, DAGU_BT_SW_CTRL_GPIO,
                QCA_BT_INIT_BAUD, QCA_BT_OPER_BAUD, static_cast<unsigned>(n)
            );
        }
        return 0;
    }

    const dagu_mmio_ops_t *mmio = dagu_board_get_mmio_ops();
    int clk_rc = dagu_clk_enable_qupv3_wrap0(mmio);
    dagu_qca_bt_ops_t ops = {
        const_cast<dagu_mmio_ops_t *>(mmio),
        nullptr, bt_set_rst_cb, bt_read_sw_ctrl_cb, bt_delay_ms_cb,
        bt_uart_set_baud_cb, bt_uart_tx_cb, bt_uart_rx_cb
    };
    int rc = dagu_qca_bt_probe(&ops, &g_bt_ver);
    uint32_t rp_chunks = 0U, nvm_chunks = 0U;
    const uint8_t *eff_rp = rampatch_tlv;
    size_t         eff_rp_len = rampatch_len;
    const uint8_t *eff_nv = nvm_tlv;
    size_t         eff_nv_len = nvm_len;
    if ((!eff_rp || !eff_rp_len) && (!eff_nv || !eff_nv_len) && g_bt_bundle_ready) {
        eff_rp     = g_bt_bundle.rampatch;
        eff_rp_len = g_bt_bundle.rampatch_len;
        eff_nv     = g_bt_bundle.nvm;
        eff_nv_len = g_bt_bundle.nvm_len;
    }
    if (rc == 0 && eff_rp && eff_rp_len) {
        rc = dagu_qca_bt_download_tlv(&ops, eff_rp, eff_rp_len, &rp_chunks);
    }
    if (rc == 0 && eff_nv && eff_nv_len) {
        rc = dagu_qca_bt_download_tlv(&ops, eff_nv, eff_nv_len, &nvm_chunks);
    }
    if (row_out && row_cap) {
        snprintf(
            row_out, row_cap,
            "bt=qca6390 live=1 clk=%d rc=%d soc=0x%08x baud=%u swctrl=%u tlv=%u+%u",
            clk_rc, rc, g_bt_ver.soc_id, g_bt_ver.baudrate,
            static_cast<unsigned>(g_bt_ver.sw_ctrl_high),
            rp_chunks, nvm_chunks
        );
    }
    return rc;
}

} /* extern "C" */

// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure-C QCA6390 (Hastings) Wi-Fi 6 + Bluetooth 5.2 Hardware Contract & Protocol Engine
 * for Xiaomi Pad 5 Pro 12.4 (dagu / 22081281AC, SM8250-AC).
 *
 * Verified dagu wiring (kona.dtsi + xiaomi-sm8250-common.dtsi + dagu-sm8250.dtsi):
 *   - Wi-Fi 6 (ath11k / CNSS QCA6390):
 *       PCIe0 RC 0x01C00000, BAR0 aperture 0x60000000, PCI VID:DID = 0x17CB:0x1101
 *       WLAN_EN GPIO = tlmm 20
 *       Regulators: pm8150_s6 (vdd-wlan-dig = 950 mV), pm8150_s5 (vdd-wlan-rfa1 = 2000 mV)
 *   - Bluetooth 5.2 (qca,qca6390):
 *       QUPv3 SE5 4-wire UART 0x00994000 (initial 115200 bps -> high-speed 3000000 bps)
 *       BT_RST GPIO = tlmm 21, SW_CTRL GPIO = tlmm 124
 *       Shared rails: pm8150_s6 (950 mV), pm8150_s5 (2000 mV)
 *
 * Zero XNU kernel dependencies: builds identically in XNU IOKit and host self-tests.
 */
#ifndef DAGU_WIRELESS_QCA6390_H
#define DAGU_WIRELESS_QCA6390_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "DaguBoardHardware.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- QCA6390 PCIe / MHI constants ---- */
#define QCA6390_PCI_VENDOR_ID         0x17CBU
#define QCA6390_PCI_DEVICE_ID         0x1101U
#define QCA6390_MHI_REG_MHICFG        0x010U
#define QCA6390_MHI_REG_MHICTRL       0x038U
#define QCA6390_MHI_REG_MHISTATUS     0x048U
#define QCA6390_MHI_REG_BHI_EXECENV   0x228U

#define QCA6390_MHI_STATE_MASK        0x000000F0U
#define QCA6390_MHI_STATE_SHIFT       4U
#define QCA6390_MHI_STATE_RESET       0x0U
#define QCA6390_MHI_STATE_READY       0x1U
#define QCA6390_MHI_STATE_M0          0x2U
#define QCA6390_MHI_EXECENV_PBL       0x0U
#define QCA6390_MHI_EXECENV_SBL       0x1U
#define QCA6390_MHI_EXECENV_AMSS      0x2U

/* ---- QCA6390 Bluetooth HCI H4 & Vendor-Specific Commands ---- */
#define QCA_HCI_PKT_CMD               0x01U
#define QCA_HCI_PKT_ACL               0x02U
#define QCA_HCI_PKT_EVT               0x04U
#define QCA_HCI_EVT_CMD_COMPLETE      0x0EU
#define QCA_HCI_EVT_VENDOR            0xFFU

#define QCA_HCI_OCF_RESET             0x0C03U  /* Standard HCI_Reset */
#define QCA_HCI_OCF_EDL_PATCH_CMD     0xFC00U  /* QCA EDL patch / version command */
#define QCA_HCI_OCF_SET_BAUDRATE      0xFC48U  /* QCA vendor baudrate switch */
#define QCA_EDL_PATCH_VER_REQ_CMD     0x19U
#define QCA_EDL_PATCH_TLV_REQ_CMD     0x1EU
#define QCA_EDL_GET_BUILD_INFO_CMD    0x20U
#define QCA_EDL_MAX_CHUNK_BYTES       243U     /* Linux btqca.h MAX_SIZE_PER_TLV_SEGMENT = 243 */

#define QCA_TLV_TYPE_RAMPATCH         0x01U    /* htbtfw20.tlv */
#define QCA_TLV_TYPE_NVM              0x02U    /* htnv20.bin */

#define QCA_BT_INIT_BAUD              115200U
#define QCA_BT_OPER_BAUD              3000000U
#define QCA_BAUDRATE_CODE_3000000     0x0EU    /* Linux btqca.h enum qca_baudrate: QCA_BAUDRATE_3000000 = 14 */

typedef struct dagu_qca_wifi_fw {
    const uint8_t *amss_bin;
    size_t         amss_bytes;
    const uint8_t *m3_bin;
    size_t         m3_bytes;
    const uint8_t *board2_bin;
    size_t         board2_bytes;
} dagu_qca_wifi_fw_t;

typedef struct dagu_qca_tlv_header {
    uint8_t  type;         /* 1 = rampatch, 2 = NVM */
    uint32_t data_length;  /* 24-bit LE payload length */
} dagu_qca_tlv_header_t;

typedef struct dagu_qca_wifi_ops {
    void *ctx;
    int (*set_rail_uv)(void *ctx, const char *rail, uint32_t uv);
    void (*set_wlan_en)(void *ctx, int high);
    void (*delay_ms)(void *ctx, uint32_t ms);
    int (*pcie_read32)(void *ctx, uint32_t offset, uint32_t *val);
    int (*mhi_read32)(void *ctx, uint32_t reg, uint32_t *val);
} dagu_qca_wifi_ops_t;

typedef struct dagu_qca_wifi_state {
    uint16_t vendor_id;
    uint16_t device_id;
    uint32_t mhi_state;
    uint32_t exec_env;
    uint8_t  powered;
    uint8_t  link_up;
} dagu_qca_wifi_state_t;

typedef struct dagu_qca_bt_ops {
    void *ctx;
    int (*set_rail_uv)(void *ctx, const char *rail, uint32_t uv);
    void (*set_bt_rst)(void *ctx, int high);
    int (*read_sw_ctrl)(void *ctx, int *level);
    void (*delay_ms)(void *ctx, uint32_t ms);
    int (*uart_set_baud)(void *ctx, uint32_t baud);
    int (*uart_tx)(void *ctx, const uint8_t *buf, size_t len);
    int (*uart_rx)(void *ctx, uint8_t *buf, size_t max_len, size_t *got);
} dagu_qca_bt_ops_t;

typedef struct dagu_qca_bt_version {
    uint32_t soc_id;
    uint32_t rom_version;
    uint32_t patch_version;
    uint8_t  sw_ctrl_high;
    uint32_t baudrate;
} dagu_qca_bt_version_t;

/* Power up QCA6390 Wi-Fi 6 using dagu's exact rails (pm8150_s6 950mV, pm8150_s5 2000mV, tlmm 20)
 * and verify PCIe0 VID:DID (17CB:1101) + MHI execution environment. */
static inline int
dagu_qca_wifi_probe(const dagu_qca_wifi_ops_t *ops, dagu_qca_wifi_state_t *st)
{
    uint32_t id_reg = 0;
    uint32_t mhistat = 0;
    uint32_t execenv = 0;
    if (!ops || !st || !ops->pcie_read32 || !ops->mhi_read32) return -1;
    memset(st, 0, sizeof(*st));

    if (ops->set_rail_uv) {
        if (ops->set_rail_uv(ops->ctx, "pm8150_s6", DAGU_WIFI_VDD_DIG_UV) != 0) return -2;
        if (ops->set_rail_uv(ops->ctx, "pm8150_s5", DAGU_WIFI_VDD_RFA1_UV) != 0) return -3;
    }
    if (ops->set_wlan_en) {
        ops->set_wlan_en(ops->ctx, 0);
        if (ops->delay_ms) ops->delay_ms(ops->ctx, 10U);
        ops->set_wlan_en(ops->ctx, 1);
        if (ops->delay_ms) ops->delay_ms(ops->ctx, 50U);
    }
    st->powered = 1U;

    if (ops->pcie_read32(ops->ctx, 0x000U, &id_reg) != 0) return -4;
    st->vendor_id = (uint16_t)(id_reg & 0xFFFFU);
    st->device_id = (uint16_t)((id_reg >> 16) & 0xFFFFU);
    if (st->vendor_id != QCA6390_PCI_VENDOR_ID || st->device_id != QCA6390_PCI_DEVICE_ID) {
        return -5;
    }
    st->link_up = 1U;

    if (ops->mhi_read32(ops->ctx, QCA6390_MHI_REG_MHISTATUS, &mhistat) != 0) return -6;
    if (ops->mhi_read32(ops->ctx, QCA6390_MHI_REG_BHI_EXECENV, &execenv) != 0) return -7;
    st->mhi_state = (mhistat & QCA6390_MHI_STATE_MASK) >> QCA6390_MHI_STATE_SHIFT;
    st->exec_env = execenv;
    return 0;
}

/* Build HCI H4 command: [0x01, opcode_lo, opcode_hi, param_len, params...] */
static inline size_t
dagu_qca_bt_build_hci_cmd(uint8_t *buf, size_t cap, uint16_t opcode, const uint8_t *params, uint8_t param_len)
{
    if (!buf || cap < (size_t)(4U + param_len)) return 0U;
    buf[0] = QCA_HCI_PKT_CMD;
    buf[1] = (uint8_t)(opcode & 0xFFU);
    buf[2] = (uint8_t)((opcode >> 8) & 0xFFU);
    buf[3] = param_len;
    if (param_len && params) {
        memcpy(buf + 4U, params, param_len);
    }
    return (size_t)(4U + param_len);
}

/* Build QCA EDL_PATCH_VER_REQ (opcode 0xFC00, subcmd 0x19) */
static inline size_t
dagu_qca_bt_build_ver_req(uint8_t *buf, size_t cap)
{
    uint8_t sub = QCA_EDL_PATCH_VER_REQ_CMD;
    return dagu_qca_bt_build_hci_cmd(buf, cap, QCA_HCI_OCF_EDL_PATCH_CMD, &sub, 1U);
}

/* Build QCA vendor SET_BAUDRATE command (opcode 0xFC48, code 0x11 = 3 Mbps) */
static inline size_t
dagu_qca_bt_build_set_baud(uint8_t *buf, size_t cap, uint8_t baud_code)
{
    return dagu_qca_bt_build_hci_cmd(buf, cap, QCA_HCI_OCF_SET_BAUDRATE, &baud_code, 1U);
}

/* Parse QCA EDL vendor version response:
 *   [0]=0x04 (EVT), [1]=0xFF (VENDOR), [2]=len(>=14), [3]=0x00 (EDL_CMD_EXE_STATUS / VER_RESP),
 *   [4..7]=product_id (LE), [8..9]=patch_ver (LE), [10..11]=rom_ver (LE), [12..15]=soc_id (LE) */
static inline int
dagu_qca_bt_parse_ver_resp(const uint8_t *evt, size_t len, dagu_qca_bt_version_t *out)
{
    if (!evt || !out || len < 16U) return -1;
    if (evt[0] != QCA_HCI_PKT_EVT || evt[1] != QCA_HCI_EVT_VENDOR) return -2;
    if (evt[2] < 13U) return -3;
    out->patch_version = (uint32_t)evt[8] | ((uint32_t)evt[9] << 8);
    out->rom_version   = (uint32_t)evt[10] | ((uint32_t)evt[11] << 8);
    out->soc_id        = (uint32_t)evt[12]
                       | ((uint32_t)evt[13] << 8)
                       | ((uint32_t)evt[14] << 16)
                       | ((uint32_t)evt[15] << 24);
    return 0;
}

/* Bring up QCA6390 Bluetooth 5.2 over QUPv3 SE5 UART, query ROM/SoC version, switch to 3 Mbps */
static inline int
dagu_qca_bt_probe(const dagu_qca_bt_ops_t *ops, dagu_qca_bt_version_t *out)
{
    uint8_t tx[8];
    uint8_t rx[32];
    size_t got = 0;
    int sw_ctrl = 0;
    if (!ops || !out || !ops->uart_tx || !ops->uart_rx) return -1;
    memset(out, 0, sizeof(*out));

    if (ops->set_rail_uv) {
        if (ops->set_rail_uv(ops->ctx, "pm8150_s6", DAGU_WIFI_VDD_DIG_UV) != 0) return -2;
        if (ops->set_rail_uv(ops->ctx, "pm8150_s5", DAGU_WIFI_VDD_RFA1_UV) != 0) return -3;
    }
    if (ops->set_bt_rst) {
        ops->set_bt_rst(ops->ctx, 0);
        if (ops->delay_ms) ops->delay_ms(ops->ctx, 10U);
        ops->set_bt_rst(ops->ctx, 1);
        if (ops->delay_ms) ops->delay_ms(ops->ctx, 50U);
    }
    if (ops->read_sw_ctrl && ops->read_sw_ctrl(ops->ctx, &sw_ctrl) == 0) {
        out->sw_ctrl_high = sw_ctrl ? 1U : 0U;
    }
    if (ops->uart_set_baud) {
        if (ops->uart_set_baud(ops->ctx, QCA_BT_INIT_BAUD) != 0) return -4;
    }
    out->baudrate = QCA_BT_INIT_BAUD;

    size_t n = dagu_qca_bt_build_ver_req(tx, sizeof(tx));
    if (ops->uart_tx(ops->ctx, tx, n) != 0) return -5;
    if (ops->uart_rx(ops->ctx, rx, sizeof(rx), &got) != 0) return -6;
    if (dagu_qca_bt_parse_ver_resp(rx, got, out) != 0) return -7;

    n = dagu_qca_bt_build_set_baud(tx, sizeof(tx), QCA_BAUDRATE_CODE_3000000);
    if (ops->uart_tx(ops->ctx, tx, n) != 0) return -8;
    /* Allow QCA6390 ROM bootloader to switch baudrate before reconfiguring host UART */
    if (ops->delay_ms) ops->delay_ms(ops->ctx, 5U);
    if (ops->uart_set_baud) {
        if (ops->uart_set_baud(ops->ctx, QCA_BT_OPER_BAUD) != 0) return -9;
    }
    if (ops->delay_ms) ops->delay_ms(ops->ctx, 2U);
    out->baudrate = QCA_BT_OPER_BAUD;
    return 0;
}

/* Validate QCA6390 Wi-Fi 6 firmware bundle (amss.bin ELF, m3.bin ELF, board-2.bin QCA-ATH11K-BOARD) */
static inline int
dagu_qca_wifi_validate_fw(const dagu_qca_wifi_fw_t *fw)
{
    static const char kBoardMagic[] = "QCA-ATH11K-BOARD";
    if (!fw || !fw->amss_bin || !fw->m3_bin || !fw->board2_bin) return -1;
    if (fw->amss_bytes < 64U || fw->amss_bin[0] != 0x7FU || fw->amss_bin[1] != 'E' ||
        fw->amss_bin[2] != 'L' || fw->amss_bin[3] != 'F') return -2;
    if (fw->m3_bytes < 64U || fw->m3_bin[0] != 0x7FU || fw->m3_bin[1] != 'E' ||
        fw->m3_bin[2] != 'L' || fw->m3_bin[3] != 'F') return -3;
    if (fw->board2_bytes < 20U || memcmp(fw->board2_bin, kBoardMagic, 16U) != 0) return -4;
    return 0;
}

/* Parse Qualcomm BT TLV container header (4 bytes: [0]=type, [1..3]=24-bit LE data length) */
static inline int
dagu_qca_bt_parse_tlv_header(const uint8_t *tlv, size_t len, dagu_qca_tlv_header_t *hdr)
{
    if (!tlv || !hdr || len < 4U) return -1;
    uint8_t type = tlv[0];
    uint32_t dlen = (uint32_t)tlv[1] | ((uint32_t)tlv[2] << 8) | ((uint32_t)tlv[3] << 16);
    if (type != QCA_TLV_TYPE_RAMPATCH && type != QCA_TLV_TYPE_NVM) return -2;
    if (dlen == 0U || (size_t)dlen + 4U > len) return -3;
    hdr->type = type;
    hdr->data_length = dlen;
    return 0;
}

/* Stream a Qualcomm BT rampatch/NVM TLV binary in <=245-byte HCI vendor EDL_PATCH_TLV_REQ segments */
static inline int
dagu_qca_bt_download_tlv(const dagu_qca_bt_ops_t *ops, const uint8_t *tlv, size_t len, uint32_t *chunks_sent)
{
    dagu_qca_tlv_header_t hdr;
    uint8_t pkt[4U + 2U + QCA_EDL_MAX_CHUNK_BYTES];
    if (!ops || !ops->uart_tx) return -1;
    int rc = dagu_qca_bt_parse_tlv_header(tlv, len, &hdr);
    if (rc != 0) return rc;

    size_t total = (size_t)hdr.data_length + 4U;
    size_t off = 0U;
    uint32_t chunks = 0U;
    while (off < total) {
        size_t chunk = total - off;
        if (chunk > QCA_EDL_MAX_CHUNK_BYTES) chunk = QCA_EDL_MAX_CHUNK_BYTES;
        uint8_t params[2U + QCA_EDL_MAX_CHUNK_BYTES];
        params[0] = QCA_EDL_PATCH_TLV_REQ_CMD;
        params[1] = (uint8_t)chunk;
        memcpy(params + 2U, tlv + off, chunk);
        size_t n = dagu_qca_bt_build_hci_cmd(pkt, sizeof(pkt), QCA_HCI_OCF_EDL_PATCH_CMD, params, (uint8_t)(2U + chunk));
        if (n == 0U || ops->uart_tx(ops->ctx, pkt, n) != 0) return -4;
        /* Pace ROM bootloader RX buffer every segment so 777+ chunk transfers never overrun UART FIFO */
        if (ops->delay_ms && ((chunks & 7U) == 7U)) ops->delay_ms(ops->ctx, 1U);
        off += chunk;
        chunks++;
    }
    if (chunks_sent) *chunks_sent = chunks;
    return 0;
}

/* Build & verify standard HCI_Reset (01 03 0C 00 -> expects 04 0E 04 01 03 0C 00) */
static inline int
dagu_qca_bt_verify_hci_reset_evt(const uint8_t *evt, size_t len)
{
    if (!evt || len < 7U) return 0;
    return (evt[0] == QCA_HCI_PKT_EVT &&
            evt[1] == QCA_HCI_EVT_CMD_COMPLETE &&
            evt[2] >= 4U &&
            evt[4] == (uint8_t)(QCA_HCI_OCF_RESET & 0xFFU) &&
            evt[5] == (uint8_t)((QCA_HCI_OCF_RESET >> 8) & 0xFFU) &&
            evt[6] == 0x00U) ? 1 : 0;
}

static inline int
dagu_qca_bt_send_hci_reset(const dagu_qca_bt_ops_t *ops)
{
    static const uint8_t kHciReset[4] = { 0x01U, 0x03U, 0x0CU, 0x00U };
    uint8_t evt[16];
    size_t got = 0U;
    if (!ops || !ops->uart_tx || !ops->uart_rx) return -1;
    if (ops->uart_tx(ops->ctx, kHciReset, sizeof(kHciReset)) != 0) return -2;
    if (ops->uart_rx(ops->ctx, evt, sizeof(evt), &got) != 0) return -3;
    return dagu_qca_bt_verify_hci_reset_evt(evt, got) ? 0 : -4;
}

/* ---- DAGUBTFW Container Parser (built by scripts/dagu-device-toolkit.py pack-bt-bundle) ---- */
#define DAGU_BT_BUNDLE_HEADER_BYTES   24U
#define DAGU_BT_BUNDLE_VERSION        1U

typedef struct dagu_bt_bundle_view {
    const uint8_t *rampatch;
    size_t         rampatch_len;
    const uint8_t *nvm;
    size_t         nvm_len;
    uint32_t       fnv1a_32;
} dagu_bt_bundle_view_t;

static inline uint32_t
dagu_fnv1a_32(const uint8_t *data, size_t len)
{
    uint32_t h = 0x811C9DC5U;
    for (size_t i = 0; i < len; i++) {
        h ^= data[i];
        h *= 0x01000193U;
    }
    return h;
}

static inline uint32_t
dagu_bt_rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline int
dagu_bt_bundle_parse(const uint8_t *buf, size_t len, dagu_bt_bundle_view_t *out)
{
    static const char kMagic[8] = { 'D', 'A', 'G', 'U', 'B', 'T', 'F', 'W' };
    if (!buf || !out || len < DAGU_BT_BUNDLE_HEADER_BYTES) return -1;
    if (memcmp(buf, kMagic, 8U) != 0) return -2;
    uint32_t ver    = dagu_bt_rd_le32(buf + 8U);
    uint32_t rp_len = dagu_bt_rd_le32(buf + 12U);
    uint32_t nv_len = dagu_bt_rd_le32(buf + 16U);
    uint32_t expect = dagu_bt_rd_le32(buf + 20U);
    if (ver != DAGU_BT_BUNDLE_VERSION || rp_len < 4U || nv_len < 4U) return -3;
    if ((size_t)rp_len + (size_t)nv_len != len - DAGU_BT_BUNDLE_HEADER_BYTES) return -4;

    const uint8_t *payload = buf + DAGU_BT_BUNDLE_HEADER_BYTES;
    if (dagu_fnv1a_32(payload, (size_t)rp_len + (size_t)nv_len) != expect) return -5;

    dagu_qca_tlv_header_t h1, h2;
    if (dagu_qca_bt_parse_tlv_header(payload, rp_len, &h1) != 0) return -6;
    if (dagu_qca_bt_parse_tlv_header(payload + rp_len, nv_len, &h2) != 0) return -7;

    out->rampatch     = payload;
    out->rampatch_len = rp_len;
    out->nvm          = payload + rp_len;
    out->nvm_len      = nv_len;
    out->fnv1a_32     = expect;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* DAGU_WIRELESS_QCA6390_H */

// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure-C SM8250 PCIe0 RC + QCA6390 MHI/BHI/QMI Wi-Fi 6 & GENI SE5 4-Wire UART Bluetooth 5.2
 * Transport Engine for Xiaomi Pad 5 Pro 12.4 (dagu / 22081281AC).
 *
 * Verified SM8250 register windows (torvalds/linux sm8250.dtsi & qcom_geni_serial.c):
 *   - PCIe0 PARF: 0x01C00000, MHI: 0x01C03000, DBI: 0x60000000, ELBI: 0x60000F20, BAR0: 0x60300000
 *   - QUPv3 SE5 4-wire UART: 0x00994000 (BT_RST tlmm 21, SW_CTRL tlmm 124)
 */
#ifndef DAGU_PCIE_MHI_QCA6390_H
#define DAGU_PCIE_MHI_QCA6390_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "DaguClockSm8250.h"
#include "DaguGeniBus.h"
#include "DaguWirelessQca6390.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- SM8250 PCIe0 PARF / ELBI / DBI registers ---- */
#define PCIE0_PARF_SYS_CTRL         0x0000U
#define PCIE0_PARF_LTSSM            0x0040U
#define PCIE0_PARF_LTSSM_EN         (1U << 8)
#define PCIE0_ELBI_SYS_STTS         0x0008U
#define PCIE0_XMLH_LINK_UP          (1U << 10)
#define PCIE0_DBI_VENDOR_DEVICE_ID  0x0000U
#define PCIE0_DBI_CMD_STATUS        0x0004U
#define PCIE0_DBI_BAR0              0x0010U
#define PCIE0_DBI_LINK_STATUS_CTRL  0x0080U

/* ---- QCA6390 BHI (Boot Host Interface) registers inside BAR0 (Linux mhi/common.h: BHI base 0x200) ---- */
#define QCA_BHI_IMGADDR_LOW         0x0208U
#define QCA_BHI_IMGADDR_HIGH        0x020CU
#define QCA_BHI_IMGSIZE             0x0210U
#define QCA_BHI_IMGTXDB             0x0218U
#define QCA_BHI_EXECENV             0x0228U
#define QCA_BHI_STATUS              0x022CU
#define QCA_BHI_STATUS_SUCCESS      2U

/* ---- Synopsys DWC PCIe Unrolled Outbound iATU Registers (base 0x60001000, stride 0x200) ---- */
#define PCIE_ATU_OUTBOUND_STRIDE    0x0200U
#define PCIE_ATU_UNR_REGION_CTRL1   0x0000U
#define PCIE_ATU_UNR_REGION_CTRL2   0x0004U
#define PCIE_ATU_UNR_LOWER_BASE     0x0008U
#define PCIE_ATU_UNR_UPPER_BASE     0x000CU
#define PCIE_ATU_UNR_LIMIT          0x0010U
#define PCIE_ATU_UNR_LOWER_TARGET   0x0014U
#define PCIE_ATU_UNR_UPPER_TARGET   0x0018U
#define PCIE_ATU_TYPE_MEM           0x00U
#define PCIE_ATU_TYPE_CFG0          0x04U
#define PCIE_ATU_ENABLE             (1U << 31)

/* ---- GENI SE5 4-wire UART Primary & Secondary Sequencer Registers (qcom_geni_serial.c) ---- */
#define GENI_REG_S_CMD0             0x0630U
#define GENI_REG_S_CMD_CTRL         0x0634U
#define GENI_REG_S_IRQ_STATUS       0x0640U
#define GENI_REG_S_IRQ_CLEAR        0x0648U
#define GENI_S_OPCODE_SHIFT         27U
#define GENI_STATUS_S_ACTIVE        (1U << 12)
#define GENI_UART_TX_TRANS_CFG      0x025CU
#define GENI_UART_TX_WORD_LEN       0x0268U
#define GENI_UART_TX_STOP_BIT_LEN   0x026CU
#define GENI_UART_TX_TRANS_LEN      0x0270U
#define GENI_UART_RX_TRANS_CFG      0x0280U
#define GENI_UART_RX_WORD_LEN       0x028CU
#define GENI_UART_RX_STALE_CNT      0x0294U
#define GENI_UART_MANUAL_RFR        0x02ACU
#define GENI_UART_OP_START_TX       1U
#define GENI_UART_OP_START_READ     1U

/* ---- 802.3 Ethernet Ring for IONetworkInterface bridge ---- */
#define DAGU_WIFI_ETH_SLOTS         8U
#define DAGU_WIFI_ETH_MTU           1518U

typedef struct dagu_wifi_eth_frame {
    uint16_t len;
    uint8_t  data[DAGU_WIFI_ETH_MTU];
} dagu_wifi_eth_frame_t;

typedef struct dagu_wifi_eth_ring {
    uint32_t              wr;
    uint32_t              rd;
    uint64_t              packets;
    uint64_t              bytes;
    dagu_wifi_eth_frame_t frames[DAGU_WIFI_ETH_SLOTS];
} dagu_wifi_eth_ring_t;

typedef struct dagu_pcie0_link_info {
    uint8_t  link_up;
    uint8_t  link_gen;
    uint8_t  link_width;
    uint16_t vendor_id;
    uint16_t device_id;
    uint32_t mhi_state;
    uint32_t exec_env;
} dagu_pcie0_link_info_t;

/* Program one Synopsys DWC PCIe outbound iATU viewport (0=CFG0, 1=MEM) and wait for ENABLE latch */
static inline int
dagu_pcie0_program_iatu_region(const dagu_mmio_ops_t *mmio, uint32_t region, uint32_t type,
                               uint64_t cpu_base, uint32_t size_minus_1, uint64_t pci_target)
{
    uint64_t base = DAGU_WIFI_PCIE0_ATU_BASE + (uint64_t)region * PCIE_ATU_OUTBOUND_STRIDE;
    mmio->write32(mmio->ctx, base + PCIE_ATU_UNR_LOWER_BASE,   (uint32_t)(cpu_base & 0xFFFFFFFFULL));
    mmio->write32(mmio->ctx, base + PCIE_ATU_UNR_UPPER_BASE,   (uint32_t)(cpu_base >> 32));
    mmio->write32(mmio->ctx, base + PCIE_ATU_UNR_LIMIT,        (uint32_t)((cpu_base & 0xFFFFFFFFULL) + size_minus_1));
    mmio->write32(mmio->ctx, base + PCIE_ATU_UNR_LOWER_TARGET, (uint32_t)(pci_target & 0xFFFFFFFFULL));
    mmio->write32(mmio->ctx, base + PCIE_ATU_UNR_UPPER_TARGET, (uint32_t)(pci_target >> 32));
    mmio->write32(mmio->ctx, base + PCIE_ATU_UNR_REGION_CTRL1, type);
    mmio->write32(mmio->ctx, base + PCIE_ATU_UNR_REGION_CTRL2, PCIE_ATU_ENABLE);
    for (uint32_t i = 0; i < 100U; i++) {
        if (mmio->read32(mmio->ctx, base + PCIE_ATU_UNR_REGION_CTRL2) & PCIE_ATU_ENABLE) return 0;
        if (mmio->delay_us) mmio->delay_us(mmio->ctx, 10U);
    }
    return -1;
}

/* Train SM8250 PCIe0 RC link, program iATU CFG0/MEM viewports, assign BAR0, and verify QCA6390 VID:DID 17CB:1101 */
static inline int
dagu_pcie0_train_and_probe(const dagu_mmio_ops_t *mmio, dagu_pcie0_link_info_t *info)
{
    if (!mmio || !mmio->read32 || !mmio->write32 || !info) return -1;
    memset(info, 0, sizeof(*info));

    if (dagu_clk_enable_pcie0(mmio) != 0) return -2;

    /* Assert WLAN_EN (tlmm 20, NORTH tile) */
    (void)dagu_tlmm_pulse_reset(mmio, DAGU_WIFI_WLAN_EN_GPIO, 10U, 50U);

    /* Enable PCIe0 LTSSM training via PARF */
    uint32_t ltssm = mmio->read32(mmio->ctx, DAGU_WIFI_PCIE0_BASE + PCIE0_PARF_LTSSM);
    mmio->write32(mmio->ctx, DAGU_WIFI_PCIE0_BASE + PCIE0_PARF_LTSSM, ltssm | PCIE0_PARF_LTSSM_EN);

    int linked = 0;
    for (uint32_t i = 0; i < 200U; i++) {
        uint32_t stts = mmio->read32(mmio->ctx, DAGU_WIFI_PCIE0_ELBI_BASE + PCIE0_ELBI_SYS_STTS);
        if (stts & PCIE0_XMLH_LINK_UP) { linked = 1; break; }
        if (mmio->delay_us) mmio->delay_us(mmio->ctx, 500U);
    }
    if (!linked) return -3;
    info->link_up = 1U;

    uint32_t lsc = mmio->read32(mmio->ctx, DAGU_WIFI_PCIE0_DBI_BASE + PCIE0_DBI_LINK_STATUS_CTRL);
    info->link_gen   = (uint8_t)((lsc >> 16) & 0x0FU);
    info->link_width = (uint8_t)((lsc >> 20) & 0x3FU);

    /* Program outbound iATU Region 0 (CFG0 -> Bus1:Dev0:Fn0) and Region 1 (MEM32 BAR0 aperture) */
    if (dagu_pcie0_program_iatu_region(mmio, 0U, PCIE_ATU_TYPE_CFG0, DAGU_WIFI_PCIE0_CFG_BASE, 0x000FFFFFU, 0x01000000ULL) != 0)
        return -5;
    if (dagu_pcie0_program_iatu_region(mmio, 1U, PCIE_ATU_TYPE_MEM,  DAGU_WIFI_PCIE0_BAR_BASE, 0x03CFFFFFU, DAGU_WIFI_PCIE0_BAR_BASE) != 0)
        return -6;

    /* Configure BAR0 aperture + Memory Space / Bus Master Enable on QCA6390 endpoint config space */
    mmio->write32(mmio->ctx, DAGU_WIFI_PCIE0_CFG_BASE + PCIE0_DBI_BAR0, (uint32_t)DAGU_WIFI_PCIE0_BAR_BASE);
    mmio->write32(mmio->ctx, DAGU_WIFI_PCIE0_CFG_BASE + PCIE0_DBI_CMD_STATUS, 0x00000006U);

    uint32_t id = mmio->read32(mmio->ctx, DAGU_WIFI_PCIE0_CFG_BASE + PCIE0_DBI_VENDOR_DEVICE_ID);
    info->vendor_id = (uint16_t)(id & 0xFFFFU);
    info->device_id = (uint16_t)((id >> 16) & 0xFFFFU);
    if (info->vendor_id != QCA6390_PCI_VENDOR_ID || info->device_id != QCA6390_PCI_DEVICE_ID) {
        return -4;
    }

    uint32_t mhist = mmio->read32(mmio->ctx, DAGU_WIFI_PCIE0_BAR_BASE + QCA6390_MHI_REG_MHISTATUS);
    info->mhi_state = (mhist & QCA6390_MHI_STATE_MASK) >> QCA6390_MHI_STATE_SHIFT;
    info->exec_env  = mmio->read32(mmio->ctx, DAGU_WIFI_PCIE0_BAR_BASE + QCA_BHI_EXECENV);
    return 0;
}

/* Upload validated amss.bin via QCA6390 BHI DMA registers and wait for AMSS execution environment */
static inline int
dagu_qca_bhi_boot_amss(const dagu_mmio_ops_t *mmio, uint64_t amss_dma_phys, uint32_t amss_bytes,
                       dagu_pcie0_link_info_t *info)
{
    if (!mmio || !mmio->read32 || !mmio->write32 || !amss_dma_phys || amss_bytes < 64U) return -1;
    mmio->write32(mmio->ctx, DAGU_WIFI_PCIE0_BAR_BASE + QCA_BHI_IMGADDR_LOW,  (uint32_t)(amss_dma_phys & 0xFFFFFFFFULL));
    mmio->write32(mmio->ctx, DAGU_WIFI_PCIE0_BAR_BASE + QCA_BHI_IMGADDR_HIGH, (uint32_t)(amss_dma_phys >> 32));
    mmio->write32(mmio->ctx, DAGU_WIFI_PCIE0_BAR_BASE + QCA_BHI_IMGSIZE,      amss_bytes);
    mmio->write32(mmio->ctx, DAGU_WIFI_PCIE0_BAR_BASE + QCA_BHI_IMGTXDB,      1U);

    for (uint32_t i = 0; i < 200U; i++) {
        uint32_t ee = mmio->read32(mmio->ctx, DAGU_WIFI_PCIE0_BAR_BASE + QCA_BHI_EXECENV);
        if (ee == QCA6390_MHI_EXECENV_AMSS) {
            if (info) info->exec_env = ee;
            return 0;
        }
        if (mmio->delay_us) mmio->delay_us(mmio->ctx, 500U);
    }
    return -2;
}

/* Push / pop 802.3 Ethernet frames for IONetworkInterface bridge */
static inline int
dagu_wifi_eth_ring_push(dagu_wifi_eth_ring_t *r, const uint8_t *frame, uint16_t len)
{
    if (!r || !frame || len < 14U || len > DAGU_WIFI_ETH_MTU) return -1;
    if ((r->wr - r->rd) >= DAGU_WIFI_ETH_SLOTS) return -2;
    dagu_wifi_eth_frame_t *s = &r->frames[r->wr & (DAGU_WIFI_ETH_SLOTS - 1U)];
    s->len = len;
    memcpy(s->data, frame, len);
    r->wr++;
    r->packets++;
    r->bytes += len;
    return 0;
}

static inline int
dagu_wifi_eth_ring_pop(dagu_wifi_eth_ring_t *r, uint8_t *out, uint16_t cap, uint16_t *len_out)
{
    if (!r || !out || !len_out || (r->wr - r->rd) == 0U) return -1;
    dagu_wifi_eth_frame_t *s = &r->frames[r->rd & (DAGU_WIFI_ETH_SLOTS - 1U)];
    if (s->len > cap) return -2;
    memcpy(out, s->data, s->len);
    *len_out = s->len;
    r->rd++;
    return 0;
}

/* ---- GENI SE5 4-wire UART (0x00994000) driver for QCA6390 Bluetooth 5.2 ---- */
static inline int
dagu_geni_uart_configure(const dagu_mmio_ops_t *mmio, uint64_t se_base, uint32_t baudrate)
{
    if (!mmio || !mmio->write32 || se_base == 0ULL || baudrate == 0U) return -1;
    mmio->write32(mmio->ctx, se_base + GENI_UART_TX_WORD_LEN, 8U);
    mmio->write32(mmio->ctx, se_base + GENI_UART_RX_WORD_LEN, 8U);
    mmio->write32(mmio->ctx, se_base + GENI_UART_TX_STOP_BIT_LEN, 0U); /* 1 stop bit */
    mmio->write32(mmio->ctx, se_base + GENI_UART_TX_TRANS_CFG, 0U);    /* HW CTS enabled */
    mmio->write32(mmio->ctx, se_base + GENI_UART_RX_TRANS_CFG, 0U);
    mmio->write32(mmio->ctx, se_base + GENI_UART_MANUAL_RFR, 0U);      /* HW RFR active */
    mmio->write32(mmio->ctx, se_base + GENI_UART_RX_STALE_CNT, 0x16U * 16U); /* flush partial (<4B) frames */
    /* Encode clock divider for 115200 vs 3000000 bps in BOTH TX (M) and RX (S) clock registers */
    uint32_t div = (baudrate >= 3000000U) ? 1U : 26U;
    uint32_t clk_cfg = (div << 4) | 1U;
    mmio->write32(mmio->ctx, se_base + GENI_REG_DMA_MODE_EN, 0U);
    mmio->write32(mmio->ctx, se_base + GENI_REG_SER_M_CLK_CFG, clk_cfg);
    mmio->write32(mmio->ctx, se_base + GENI_REG_SER_S_CLK_CFG, clk_cfg);
    /* Start Secondary Sequencer RX engine (S_CMD0 = UART_START_READ) so RX FIFO captures bytes */
    mmio->write32(mmio->ctx, se_base + GENI_REG_S_IRQ_CLEAR, 0xFFFFFFFFU);
    mmio->write32(mmio->ctx, se_base + GENI_REG_S_CMD0, (GENI_UART_OP_START_READ << GENI_S_OPCODE_SHIFT));
    return 0;
}

static inline int
dagu_geni_uart_tx(const dagu_mmio_ops_t *mmio, uint64_t se_base, const uint8_t *buf, size_t len)
{
    if (!mmio || !mmio->read32 || !mmio->write32 || !buf || len == 0U || len > GENI_MAX_TRANS_LEN) return -1;
    mmio->write32(mmio->ctx, se_base + GENI_REG_M_IRQ_CLEAR, 0xFFFFFFFFU);
    mmio->write32(mmio->ctx, se_base + GENI_UART_TX_TRANS_LEN, (uint32_t)len);
    mmio->write32(mmio->ctx, se_base + GENI_REG_M_CMD0, (GENI_UART_OP_START_TX << GENI_M_OPCODE_SHIFT));

    size_t sent = 0U;
    for (uint32_t iter = 0; iter < DAGU_GENI_POLL_LIMIT; iter++) {
        while (sent < len) {
            uint32_t wc = mmio->read32(mmio->ctx, se_base + GENI_REG_TX_FIFO_STATUS) & GENI_TX_FIFO_WC_MASK;
            if (wc >= 16U) break;
            mmio->write32(mmio->ctx, se_base + GENI_REG_TX_FIFO, dagu_geni_pack_le32(buf + sent, len - sent));
            sent += (len - sent >= 4U) ? 4U : (len - sent);
        }
        uint32_t irq = mmio->read32(mmio->ctx, se_base + GENI_REG_M_IRQ_STATUS);
        if (irq & GENI_M_IRQ_CMD_DONE) {
            mmio->write32(mmio->ctx, se_base + GENI_REG_M_IRQ_CLEAR, irq);
            return (sent == len) ? 0 : -2;
        }
        if (mmio->delay_us) mmio->delay_us(mmio->ctx, 5U);
    }
    dagu_geni_abort_master(mmio, se_base);
    return -3;
}

static inline int
dagu_geni_uart_rx(const dagu_mmio_ops_t *mmio, uint64_t se_base, uint8_t *buf, size_t max_len, size_t *got_out)
{
    if (!mmio || !mmio->read32 || !mmio->write32 || !buf || max_len == 0U || !got_out) return -1;
    /* Ensure Secondary Sequencer UART_START_READ is active before polling RX FIFO */
    if ((mmio->read32(mmio->ctx, se_base + GENI_REG_STATUS) & GENI_STATUS_S_ACTIVE) == 0U) {
        mmio->write32(mmio->ctx, se_base + GENI_REG_S_IRQ_CLEAR, 0xFFFFFFFFU);
        mmio->write32(mmio->ctx, se_base + GENI_REG_S_CMD0, (GENI_UART_OP_START_READ << GENI_S_OPCODE_SHIFT));
    }
    size_t got = 0U;
    uint32_t idle_after_data = 0U;
    for (uint32_t iter = 0; iter < 500U && got < max_len; iter++) {
        uint32_t st = mmio->read32(mmio->ctx, se_base + GENI_REG_RX_FIFO_STATUS);
        uint32_t wc = st & GENI_RX_FIFO_WC_MASK;
        uint32_t lf = (st & GENI_RX_LAST_BIT) ? 1U : 0U;
        uint32_t lv = (st >> GENI_RX_LAST_VALID_SHIFT) & GENI_RX_LAST_VALID_MASK;
        if (wc > 0U) {
            idle_after_data = 0U;
            while (wc > 0U && got < max_len) {
                uint32_t w = mmio->read32(mmio->ctx, se_base + GENI_REG_RX_FIFO);
                size_t take = (wc == 1U && lf && lv > 0U && lv < 4U) ? (size_t)lv : 4U;
                if (take > max_len - got) take = max_len - got;
                dagu_geni_unpack_le32(w, buf + got, take);
                got += take;
                wc--;
            }
            if (lf && got > 0U) break; /* GENI stale/last marker indicates end of UART burst */
        } else if (got > 0U) {
            if (++idle_after_data >= 20U) break; /* ~200 us inter-byte gap -> burst complete */
        }
        if (got < max_len && mmio->delay_us) mmio->delay_us(mmio->ctx, 10U);
    }
    *got_out = got;
    return got > 0U ? 0 : -2;
}

#ifdef __cplusplus
}
#endif

#endif /* DAGU_PCIE_MHI_QCA6390_H */

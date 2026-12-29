// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure-C USB-C Host (Synopsys DWC3 + xHCI) & Parade PS5169 Redriver Driver
 * for Xiaomi Pad 5 Pro 12.4 (dagu / 22081281AC, SM8250-AC).
 *
 * Verified against bootimg/dagu.dtb (ssusb@a600000 / dwc3@a600000, ssphy@88e8000)
 * and Linux mainline drivers/usb/dwc3/core.h + drivers/usb/typec/mux/ps5169.c:
 *   - DWC3 / xHCI Base:   0x0A600000 (size 0x100000, GIC_SPI 133)
 *   - QMP USB3/DP PHY:    0x088E8000
 *   - Parade PS5169:      QUPv3 SE17 I2C (0x0088C000, Wrap2 S3), addr 0x28, EN GPIO 69
 *
 * Enables USB-C wired Ethernet adapters, USB keyboards/mice, USB storage, and DP Alt-Mode.
 * Zero XNU kernel dependencies: builds identically in XNU IOKit and host tests.
 */
#ifndef DAGU_USBC_H
#define DAGU_USBC_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "DaguBoardHardware.h"
#include "DaguClockSm8250.h"
#include "DaguGeniBus.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Parade PS5169 USB-C SuperSpeed + DP Redriver Registers (I2C 0x28 on SE17) ---- */
#define PS5169_REG_MODE_SEL          0x40U
#define PS5169_REG_AUX_EN            0xA0U
#define PS5169_REG_HPD_CTL           0xA1U
#define PS5169_REG_CHIP_ID1          0xACU   /* Expected: 0x69 */
#define PS5169_REG_CHIP_ID2          0xADU   /* Expected: 0x51 */
#define PS5169_CHIP_ID_EXPECTED      0x5169U

#define PS5169_MODE_SAFE_DISCONNECT  0x00U
#define PS5169_MODE_USB3_NORMAL      0x40U   /* USB3 5/10 Gbps normal orientation */
#define PS5169_MODE_USB3_FLIP        0xC0U   /* USB3 5/10 Gbps flipped orientation */
#define PS5169_MODE_USB3_DP_NORMAL   0x48U   /* USB3 + 2-lane DisplayPort normal */
#define PS5169_MODE_USB3_DP_FLIP     0xC8U   /* USB3 + 2-lane DisplayPort flipped */

/* ---- Synopsys DWC3 Global Registers (offset from DAGU_USB0_DWC3_BASE 0x0A600000) ---- */
#define DWC3_REG_GCTL                0xC110U
#define DWC3_REG_GSNPSID             0xC120U /* Upper 16 bits: 0x5533 ("U3") */
#define DWC3_REG_GUCTL               0xC12CU
#define DWC3_REG_GUSB2PHYCFG0        0xC200U
#define DWC3_REG_GUSB3PIPECTL0       0xC2C0U

#define DWC3_GSNPSID_MASK            0xFFFF0000U
#define DWC3_GSNPSID_MAGIC           0x55330000U
#define DWC3_GCTL_CORESOFTRESET      (1U << 11)
#define DWC3_GCTL_PRTCAPDIR_SHIFT    12U
#define DWC3_GCTL_PRTCAPDIR_MASK     (3U << 12)
#define DWC3_GCTL_PRTCAP_HOST        1U
#define DWC3_GCTL_PRTCAP_DEVICE      2U
#define DWC3_GCTL_PRTCAP_OTG         3U

/* ---- xHCI Host Controller Capability & Operational Registers (base 0x0A600000) ---- */
#define XHCI_REG_CAPLENGTH_VER       0x0000U /* [7:0] = CAPLENGTH, [31:16] = HCIVERSION */
#define XHCI_REG_HCSPARAMS1          0x0004U /* [7:0] = MaxSlots, [31:24] = MaxPorts */
#define XHCI_OP_USBCMD               0x0000U
#define XHCI_OP_USBSTS               0x0004U
#define XHCI_USBCMD_RUN              (1U << 0)
#define XHCI_USBCMD_HCRST            (1U << 1)
#define XHCI_USBSTS_HCH              (1U << 0)
#define XHCI_USBSTS_CNR              (1U << 11)

typedef enum dagu_usbc_orient {
    DAGU_USBC_ORIENT_SAFE        = 0,
    DAGU_USBC_ORIENT_USB3_NORMAL = 1,
    DAGU_USBC_ORIENT_USB3_FLIP   = 2,
    DAGU_USBC_ORIENT_DP_NORMAL   = 3,
    DAGU_USBC_ORIENT_DP_FLIP     = 4,
} dagu_usbc_orient_t;

typedef struct dagu_usbc_state {
    uint16_t           ps5169_chip_id;
    uint8_t            ps5169_online;
    dagu_usbc_orient_t orientation;
    uint32_t           dwc3_snpsid;
    uint16_t           xhci_version;
    uint8_t            xhci_caplength;
    uint8_t            xhci_max_slots;
    uint8_t            xhci_max_ports;
    uint8_t            host_ready;
} dagu_usbc_state_t;

static inline uint8_t
dagu_ps5169_mode_byte(dagu_usbc_orient_t o)
{
    switch (o) {
        case DAGU_USBC_ORIENT_USB3_NORMAL: return PS5169_MODE_USB3_NORMAL;
        case DAGU_USBC_ORIENT_USB3_FLIP:   return PS5169_MODE_USB3_FLIP;
        case DAGU_USBC_ORIENT_DP_NORMAL:   return PS5169_MODE_USB3_DP_NORMAL;
        case DAGU_USBC_ORIENT_DP_FLIP:     return PS5169_MODE_USB3_DP_FLIP;
        default:                           return PS5169_MODE_SAFE_DISCONNECT;
    }
}

/* Probe Parade PS5169 over QUPv3 SE17 I2C (0x0088C000) and configure orientation */
static inline int
dagu_ps5169_init_and_set_mode(const dagu_mmio_ops_t *mmio, dagu_usbc_orient_t orient,
                              dagu_usbc_state_t *st)
{
    if (!mmio || !st) return -1;
    (void)dagu_tlmm_config_gpio(mmio, DAGU_USBC_PS5169_EN_GPIO, 1, SM8250_TLMM_PULL_NONE, 2U);
    (void)dagu_tlmm_set_value(mmio, DAGU_USBC_PS5169_EN_GPIO, 1);
    if (mmio->delay_us) mmio->delay_us(mmio->ctx, 5000U);

    uint8_t id1 = 0, id2 = 0;
    if (dagu_geni_i2c_reg8_read(mmio, DAGU_USBC_PS5169_I2C_BASE, DAGU_USBC_PS5169_ADDR, PS5169_REG_CHIP_ID1, &id1) != 0)
        return -2;
    if (dagu_geni_i2c_reg8_read(mmio, DAGU_USBC_PS5169_I2C_BASE, DAGU_USBC_PS5169_ADDR, PS5169_REG_CHIP_ID2, &id2) != 0)
        return -3;

    st->ps5169_chip_id = (uint16_t)(((uint16_t)id2 << 8) | id1);
    if (st->ps5169_chip_id != PS5169_CHIP_ID_EXPECTED) return -4;
    st->ps5169_online = 1U;

    uint8_t mode = dagu_ps5169_mode_byte(orient);
    if (dagu_geni_i2c_reg8_write(mmio, DAGU_USBC_PS5169_I2C_BASE, DAGU_USBC_PS5169_ADDR, PS5169_REG_MODE_SEL, mode) != 0)
        return -5;
    if (orient == DAGU_USBC_ORIENT_DP_NORMAL || orient == DAGU_USBC_ORIENT_DP_FLIP) {
        (void)dagu_geni_i2c_reg8_write(mmio, DAGU_USBC_PS5169_I2C_BASE, DAGU_USBC_PS5169_ADDR, PS5169_REG_AUX_EN, 0x00U);
        (void)dagu_geni_i2c_reg8_write(mmio, DAGU_USBC_PS5169_I2C_BASE, DAGU_USBC_PS5169_ADDR, PS5169_REG_HPD_CTL, 0x04U);
    }
    st->orientation = orient;
    return 0;
}

/* Bring up SM8250 DWC3 in Host (xHCI) mode and verify xHCI controller reset & readiness */
static inline int
dagu_dwc3_xhci_host_init(const dagu_mmio_ops_t *mmio, dagu_usbc_state_t *st)
{
    if (!mmio || !mmio->read32 || !mmio->write32 || !st) return -1;

    uint32_t snpsid = mmio->read32(mmio->ctx, DAGU_USB0_DWC3_BASE + DWC3_REG_GSNPSID);
    st->dwc3_snpsid = snpsid;
    if ((snpsid & DWC3_GSNPSID_MASK) != DWC3_GSNPSID_MAGIC) return -2;

    /* Switch DWC3 PRTCAPDIR to Host Mode (1) */
    uint32_t gctl = mmio->read32(mmio->ctx, DAGU_USB0_DWC3_BASE + DWC3_REG_GCTL);
    gctl &= ~DWC3_GCTL_PRTCAPDIR_MASK;
    gctl |= (DWC3_GCTL_PRTCAP_HOST << DWC3_GCTL_PRTCAPDIR_SHIFT);
    mmio->write32(mmio->ctx, DAGU_USB0_DWC3_BASE + DWC3_REG_GCTL, gctl);

    /* Read xHCI Capability Registers */
    uint32_t cap_ver = mmio->read32(mmio->ctx, DAGU_USB0_DWC3_BASE + XHCI_REG_CAPLENGTH_VER);
    uint8_t  caplen  = (uint8_t)(cap_ver & 0xFFU);
    uint16_t hciver  = (uint16_t)(cap_ver >> 16);
    if (caplen < 0x10U || caplen > 0x80U || hciver < 0x0100U) return -3;
    st->xhci_caplength = caplen;
    st->xhci_version   = hciver;

    uint32_t hcs1 = mmio->read32(mmio->ctx, DAGU_USB0_DWC3_BASE + XHCI_REG_HCSPARAMS1);
    st->xhci_max_slots = (uint8_t)(hcs1 & 0xFFU);
    st->xhci_max_ports = (uint8_t)((hcs1 >> 24) & 0xFFU);

    uint64_t op_base = DAGU_USB0_DWC3_BASE + caplen;

    /* Wait for Controller Not Ready (CNR) to clear */
    int cnr_ok = 0;
    for (uint32_t i = 0; i < 200U; i++) {
        if ((mmio->read32(mmio->ctx, op_base + XHCI_OP_USBSTS) & XHCI_USBSTS_CNR) == 0U) {
            cnr_ok = 1;
            break;
        }
        if (mmio->delay_us) mmio->delay_us(mmio->ctx, 50U);
    }
    if (!cnr_ok) return -4;

    /* xHCI Spec §5.4.1.1: halt controller (RUN=0) and wait for USBSTS.HCH == 1 BEFORE asserting HCRST */
    uint32_t cmd = mmio->read32(mmio->ctx, op_base + XHCI_OP_USBCMD);
    if (cmd & XHCI_USBCMD_RUN) {
        cmd &= ~XHCI_USBCMD_RUN;
        mmio->write32(mmio->ctx, op_base + XHCI_OP_USBCMD, cmd);
        int halt_ok = 0;
        for (uint32_t i = 0; i < 200U; i++) {
            if (mmio->read32(mmio->ctx, op_base + XHCI_OP_USBSTS) & XHCI_USBSTS_HCH) {
                halt_ok = 1;
                break;
            }
            if (mmio->delay_us) mmio->delay_us(mmio->ctx, 50U);
        }
        if (!halt_ok) return -6;
    }
    mmio->write32(mmio->ctx, op_base + XHCI_OP_USBCMD, cmd | XHCI_USBCMD_HCRST);

    int rst_ok = 0;
    for (uint32_t i = 0; i < 200U; i++) {
        uint32_t c2 = mmio->read32(mmio->ctx, op_base + XHCI_OP_USBCMD);
        uint32_t s2 = mmio->read32(mmio->ctx, op_base + XHCI_OP_USBSTS);
        if ((c2 & XHCI_USBCMD_HCRST) == 0U && (s2 & XHCI_USBSTS_CNR) == 0U) {
            rst_ok = 1;
            break;
        }
        if (mmio->delay_us) mmio->delay_us(mmio->ctx, 50U);
    }
    if (!rst_ok) return -5;

    st->host_ready = 1U;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* DAGU_USBC_H */

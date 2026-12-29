// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC) USB-C Host (DWC3 xHCI + Parade PS5169) Service.
 *
 * Brings up GCC USB30 Primary GDSC + clocks + QUPv3 Wrap2 SE17 clock, initializes the
 * Parade PS5169 USB-C SuperSpeed/DP redriver, switches Synopsys DWC3 into xHCI Host mode,
 * and exposes orientation/DP Alt-Mode reconfiguration for USB-C Ethernet, HID, and storage.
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
#include "DaguUsbC.h"

extern "C" {

extern const dagu_mmio_ops_t *dagu_board_get_mmio_ops(void);

static dagu_usbc_state_t g_dagu_usbc_st = {};

int
dagu_usbc_service_start(int live, char *row_out, size_t row_cap)
{
    memset(&g_dagu_usbc_st, 0, sizeof(g_dagu_usbc_st));

    if (!live) {
        if (row_out && row_cap) {
            snprintf(
                row_out, row_cap,
                "usbc=dwc3+ps5169 live=0 dwc3=0x%llx phy=0x%llx ps5169=0x%llx(0x%02x) en=%u",
                (unsigned long long)DAGU_USB0_DWC3_BASE,
                (unsigned long long)DAGU_USB0_QMP_PHY_BASE,
                (unsigned long long)DAGU_USBC_PS5169_I2C_BASE,
                DAGU_USBC_PS5169_ADDR, DAGU_USBC_PS5169_EN_GPIO
            );
        }
        return 0;
    }

    const dagu_mmio_ops_t *mmio = dagu_board_get_mmio_ops();
    int clk_w2  = dagu_clk_enable_qupv3_wrap2(mmio);
    int clk_usb = dagu_clk_enable_usb30_prim(mmio);
    int ps_rc   = dagu_ps5169_init_and_set_mode(mmio, DAGU_USBC_ORIENT_USB3_NORMAL, &g_dagu_usbc_st);
    int xh_rc   = dagu_dwc3_xhci_host_init(mmio, &g_dagu_usbc_st);

    if (row_out && row_cap) {
        snprintf(
            row_out, row_cap,
            "usbc=dwc3+ps5169 live=1 clk=%d/%d ps=%d(0x%04x) xhci=%d(v%x.%02x,ports=%u,slots=%u)",
            clk_w2, clk_usb, ps_rc, static_cast<unsigned>(g_dagu_usbc_st.ps5169_chip_id),
            xh_rc,
            static_cast<unsigned>(g_dagu_usbc_st.xhci_version >> 8),
            static_cast<unsigned>(g_dagu_usbc_st.xhci_version & 0xFFU),
            static_cast<unsigned>(g_dagu_usbc_st.xhci_max_ports),
            static_cast<unsigned>(g_dagu_usbc_st.xhci_max_slots)
        );
    }
    return (clk_w2 == 0 && clk_usb == 0 && ps_rc == 0 && xh_rc == 0) ? 0 : -1;
}

int
dagu_usbc_set_orientation(int orient_mode)
{
    dagu_usbc_orient_t o = (orient_mode == 2) ? DAGU_USBC_ORIENT_USB3_FLIP :
                           (orient_mode == 3) ? DAGU_USBC_ORIENT_DP_NORMAL :
                           (orient_mode == 4) ? DAGU_USBC_ORIENT_DP_FLIP :
                           (orient_mode == 0) ? DAGU_USBC_ORIENT_SAFE :
                                                DAGU_USBC_ORIENT_USB3_NORMAL;
    return dagu_ps5169_init_and_set_mode(dagu_board_get_mmio_ops(), o, &g_dagu_usbc_st);
}

const dagu_usbc_state_t *
dagu_usbc_get_state(void)
{
    return &g_dagu_usbc_st;
}

} /* extern "C" */

// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure-C Himax HX83121 SPI Touch Controller Engine for Xiaomi Pad 5 Pro 12.4 (dagu).
 *
 * Bus:  qupv3_se4_spi (0x00990000, CS 0, 4 MHz, SPI_CPHA=1)
 * GPIO: IRQ = tlmm 39 (falling edge), RESET = tlmm 100 (active low)
 * Area: 1600 x 2560 (portrait native panel coordinates), up to 10 contacts
 *
 * Zero XNU kernel dependencies: compiles identically inside XNU IOKit and host unit tests.
 */
#ifndef DAGU_TOUCH_HIMAX_H
#define DAGU_TOUCH_HIMAX_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "DaguBoardHardware.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Himax SPI transport opcodes */
#define HX_SPI_CMD_WRITE          0xF2U
#define HX_SPI_CMD_READ           0xF3U
#define HX_REG_AHB_ADDR           0x00U
#define HX_REG_AHB_RDATA          0x08U
#define HX_REG_AHB_ACCESS_DIR     0x0CU
#define HX_REG_CONTI_BURST        0x13U
#define HX_REG_AUTO_ADD4          0x0DU
#define HX_REG_EVENT_STACK        0x30U

/* Himax HX83121A IC identification registers */
#define HX_AHB_ICID_ADDR          0x900000D0U
#define HX_ICID_HX83121A_MASK     0xFFFFFF00U
#define HX_ICID_HX83121A_VAL      0x83121A00U
#define HX_ICID_HX831210_VAL      0x83121000U

/* Multi-touch packet geometry (10 fingers * 4 bytes + 10 sizes + 6 header/meta = 56 bytes) */
#define HX_MAX_CONTACTS           10U
#define HX_PT_DATA_BYTES          40U
#define HX_PT_SIZE_BYTES          10U
#define HX_PACKET_BYTES           56U

typedef struct dagu_hx_contact {
    uint8_t  id;
    uint8_t  active;
    uint16_t x;
    uint16_t y;
    uint8_t  width;
} dagu_hx_contact_t;

typedef struct dagu_hx_frame {
    uint8_t           count;
    uint8_t           palm;
    uint8_t           checksum_ok;
    dagu_hx_contact_t contacts[HX_MAX_CONTACTS];
} dagu_hx_frame_t;

typedef struct dagu_hx_spi_ops {
    void *ctx;
    int (*xfer)(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len);
    void (*set_reset)(void *ctx, int high);
    void (*delay_ms)(void *ctx, uint32_t ms);
} dagu_hx_spi_ops_t;

/* Build a 7-byte Himax SPI AHB register-write frame: [0xF2, reg, b0, b1, b2, b3] */
static inline size_t
dagu_hx_build_reg_write(uint8_t *buf, uint8_t reg, uint32_t val_le)
{
    buf[0] = HX_SPI_CMD_WRITE;
    buf[1] = reg;
    buf[2] = (uint8_t)(val_le & 0xFFU);
    buf[3] = (uint8_t)((val_le >> 8) & 0xFFU);
    buf[4] = (uint8_t)((val_le >> 16) & 0xFFU);
    buf[5] = (uint8_t)((val_le >> 24) & 0xFFU);
    return 6U;
}

/* Build a Himax SPI read header: [0xF3, reg, 0x00 (dummy)] followed by `read_len` clocked bytes */
static inline size_t
dagu_hx_build_reg_read_hdr(uint8_t *buf, uint8_t reg)
{
    buf[0] = HX_SPI_CMD_READ;
    buf[1] = reg;
    buf[2] = 0x00U;
    return 3U;
}

static inline int
dagu_hx_is_supported_icid(uint32_t icid)
{
    uint32_t masked = icid & HX_ICID_HX83121A_MASK;
    return (masked == HX_ICID_HX83121A_VAL || masked == HX_ICID_HX831210_VAL) ? 1 : 0;
}

static inline int
dagu_hx_read_ahb_u32(const dagu_hx_spi_ops_t *ops, uint32_t ahb_addr, uint32_t *out_val)
{
    uint8_t tx[8];
    uint8_t rx[8];
    if (!ops || !ops->xfer || !out_val) return -1;

    /* 1. Write target 32-bit AHB address to reg 0x00 */
    dagu_hx_build_reg_write(tx, HX_REG_AHB_ADDR, ahb_addr);
    if (ops->xfer(ops->ctx, tx, rx, 6U) != 0) return -2;

    /* 2. Trigger single AHB read via reg 0x0C = 0x00 */
    tx[0] = HX_SPI_CMD_WRITE;
    tx[1] = HX_REG_AHB_ACCESS_DIR;
    tx[2] = 0x00U;
    if (ops->xfer(ops->ctx, tx, rx, 3U) != 0) return -3;

    /* 3. Read 4 data bytes from reg 0x08 (with 1 dummy byte) */
    memset(tx, 0, sizeof(tx));
    memset(rx, 0, sizeof(rx));
    dagu_hx_build_reg_read_hdr(tx, HX_REG_AHB_RDATA);
    if (ops->xfer(ops->ctx, tx, rx, 7U) != 0) return -4;

    *out_val = (uint32_t)rx[3]
             | ((uint32_t)rx[4] << 8)
             | ((uint32_t)rx[5] << 16)
             | ((uint32_t)rx[6] << 24);
    return 0;
}

/* Hardware reset + IC ID probe sequence for dagu Himax HX83121 */
static inline int
dagu_hx_probe(const dagu_hx_spi_ops_t *ops, uint32_t *icid_out)
{
    uint32_t icid = 0;
    if (!ops || !ops->xfer) return -1;
    if (ops->set_reset) {
        ops->set_reset(ops->ctx, 0);
        if (ops->delay_ms) ops->delay_ms(ops->ctx, 20U);
        ops->set_reset(ops->ctx, 1);
        if (ops->delay_ms) ops->delay_ms(ops->ctx, 50U);
    }
    int rc = dagu_hx_read_ahb_u32(ops, HX_AHB_ICID_ADDR, &icid);
    if (rc != 0) return rc;
    if (icid_out) *icid_out = icid;
    return dagu_hx_is_supported_icid(icid) ? 0 : -5;
}

/*
 * Verify Himax 56-byte event stack packet checksum:
 *   8-bit modular sum of all 56 bytes must equal 0x00 (rejecting all-0x00 / all-0xFF bus errors).
 */
static inline int
dagu_hx_verify_checksum(const uint8_t *pkt, size_t len)
{
    uint32_t sum = 0;
    int all_zero = 1;
    int all_ff = 1;
    if (!pkt || len < HX_PACKET_BYTES) return 0;
    for (size_t i = 0; i < HX_PACKET_BYTES; i++) {
        sum += pkt[i];
        if (pkt[i] != 0x00U) all_zero = 0;
        if (pkt[i] != 0xFFU) all_ff = 0;
    }
    if (all_zero || all_ff) return 0;
    return ((sum & 0xFFU) == 0U) ? 1 : 0;
}

/*
 * Parse a 56-byte Himax HX83121 multi-touch event packet into clamped dagu (1600x2560) contacts.
 * Packet layout (standard Himax HX_MAX_PT=10):
 *   [0..39]  10 contacts x 4 bytes: big-endian X (u16), big-endian Y (u16); 0xFFFF = inactive
 *   [40..49] 10 contact widths/pressures (u8)
 *   [50..51] state/info bytes (bit 0x80 on [52] = palm indicator, low nibble of [52] = point count)
 *   [55]     checksum byte so sum(pkt[0..55]) & 0xFF == 0
 */
static inline int
dagu_hx_parse_packet(const uint8_t *pkt, size_t len, dagu_hx_frame_t *out)
{
    if (!pkt || !out || len < HX_PACKET_BYTES) return -1;
    memset(out, 0, sizeof(*out));
    if (!dagu_hx_verify_checksum(pkt, len)) {
        out->checksum_ok = 0;
        return -2;
    }
    out->checksum_ok = 1;
    out->palm = (pkt[52] & 0x80U) ? 1U : 0U;

    uint8_t active_count = 0;
    for (uint8_t i = 0; i < HX_MAX_CONTACTS; i++) {
        uint16_t raw_x = (uint16_t)(((uint16_t)pkt[i * 4U] << 8) | pkt[i * 4U + 1U]);
        uint16_t raw_y = (uint16_t)(((uint16_t)pkt[i * 4U + 2U] << 8) | pkt[i * 4U + 3U]);
        out->contacts[i].id = i;
        if (raw_x == 0xFFFFU || raw_y == 0xFFFFU) {
            out->contacts[i].active = 0;
            continue;
        }
        if (raw_x >= DAGU_TOUCH_MAX_X) raw_x = (uint16_t)(DAGU_TOUCH_MAX_X - 1U);
        if (raw_y >= DAGU_TOUCH_MAX_Y) raw_y = (uint16_t)(DAGU_TOUCH_MAX_Y - 1U);
        out->contacts[i].active = 1;
        out->contacts[i].x = raw_x;
        out->contacts[i].y = raw_y;
        out->contacts[i].width = pkt[HX_PT_DATA_BYTES + i];
        active_count++;
    }
    out->count = active_count;
    return 0;
}

/* ---- macOS IOHIDDevice Multi-Touch Report Engine & Display Orientation ---- */
typedef enum dagu_hx_orientation {
    DAGU_HX_ROT_0   = 0,  /* Portrait native:  1600 x 2560 */
    DAGU_HX_ROT_90  = 1,  /* Landscape CW 90:  2560 x 1600 */
    DAGU_HX_ROT_180 = 2,  /* Portrait flipped: 1600 x 2560 */
    DAGU_HX_ROT_270 = 3,  /* Landscape CCW 90: 2560 x 1600 */
} dagu_hx_orientation_t;

/* Packed HID Multi-Touch Input Report (Report ID 0x01):
 *   [0]      Report ID (0x01)
 *   [1]      Active contact count (0..10)
 *   [2..61]  10 slots x 6 bytes: [flags(bit0=tip,bit1=in_range), contact_id, x_lo, x_hi, y_lo, y_hi]
 * Total = 62 bytes (fits in a single USB/IOHIDDevice report buffer). */
#define DAGU_HX_HID_REPORT_ID     0x01U
#define DAGU_HX_HID_SLOT_BYTES    6U
#define DAGU_HX_HID_REPORT_BYTES  (2U + HX_MAX_CONTACTS * DAGU_HX_HID_SLOT_BYTES)

typedef struct dagu_hx_hid_state {
    dagu_hx_orientation_t orientation;
    uint16_t              prev_active_mask;
    uint32_t              frames_ok;
    uint32_t              frames_bad_csum;
    uint32_t              palm_suppressed;
} dagu_hx_hid_state_t;

/* Read 56-byte event stack frame directly from HX83121 over SPI and parse it */
static inline int
dagu_hx_read_event_frame(const dagu_hx_spi_ops_t *ops, dagu_hx_frame_t *out)
{
    uint8_t tx[3U + HX_PACKET_BYTES];
    uint8_t rx[3U + HX_PACKET_BYTES];
    if (!ops || !ops->xfer || !out) return -1;
    memset(tx, 0, sizeof(tx));
    memset(rx, 0, sizeof(rx));
    dagu_hx_build_reg_read_hdr(tx, HX_REG_EVENT_STACK);
    if (ops->xfer(ops->ctx, tx, rx, sizeof(tx)) != 0) return -3;
    return dagu_hx_parse_packet(rx + 3U, HX_PACKET_BYTES, out);
}

/* Transform native portrait (1600x2560) touch coordinates to active macOS desktop orientation */
static inline void
dagu_hx_transform_coords(dagu_hx_orientation_t rot, uint16_t in_x, uint16_t in_y,
                         uint16_t *out_x, uint16_t *out_y)
{
    uint16_t max_x = (uint16_t)(DAGU_TOUCH_MAX_X - 1U);
    uint16_t max_y = (uint16_t)(DAGU_TOUCH_MAX_Y - 1U);
    if (in_x > max_x) in_x = max_x;
    if (in_y > max_y) in_y = max_y;
    switch (rot) {
        case DAGU_HX_ROT_90:
            *out_x = in_y;
            *out_y = (uint16_t)(max_x - in_x);
            break;
        case DAGU_HX_ROT_180:
            *out_x = (uint16_t)(max_x - in_x);
            *out_y = (uint16_t)(max_y - in_y);
            break;
        case DAGU_HX_ROT_270:
            *out_x = (uint16_t)(max_y - in_y);
            *out_y = in_x;
            break;
        case DAGU_HX_ROT_0:
        default:
            *out_x = in_x;
            *out_y = in_y;
            break;
    }
}

/* Convert parsed HX83121 frame into a 62-byte macOS IOHIDDevice multi-touch report.
 * Handles palm rejection cleanly (forces tip_switch=0 for all contacts so no finger sticks). */
static inline size_t
dagu_hx_build_hid_report(dagu_hx_hid_state_t *st, const dagu_hx_frame_t *frame,
                         uint8_t out_report[DAGU_HX_HID_REPORT_BYTES])
{
    if (!st || !frame || !out_report) return 0U;
    memset(out_report, 0, DAGU_HX_HID_REPORT_BYTES);
    out_report[0] = DAGU_HX_HID_REPORT_ID;

    if (!frame->checksum_ok) {
        st->frames_bad_csum++;
        return 0U;
    }
    st->frames_ok++;

    int suppress = frame->palm ? 1 : 0;
    if (suppress) st->palm_suppressed++;

    uint16_t new_mask = 0;
    uint8_t reported = 0;
    for (uint8_t i = 0; i < HX_MAX_CONTACTS; i++) {
        uint8_t *slot = out_report + 2U + (size_t)i * DAGU_HX_HID_SLOT_BYTES;
        uint8_t active = (!suppress && frame->contacts[i].active) ? 1U : 0U;
        uint8_t was_active = (st->prev_active_mask & (1U << i)) ? 1U : 0U;

        slot[1] = i; /* stable Contact Identifier 0..9 */
        if (active) {
            uint16_t tx = 0, ty = 0;
            dagu_hx_transform_coords(st->orientation, frame->contacts[i].x, frame->contacts[i].y, &tx, &ty);
            slot[0] = 0x03U; /* bit0 = Tip Switch, bit1 = In Range */
            slot[2] = (uint8_t)(tx & 0xFFU);
            slot[3] = (uint8_t)((tx >> 8) & 0xFFU);
            slot[4] = (uint8_t)(ty & 0xFFU);
            slot[5] = (uint8_t)((ty >> 8) & 0xFFU);
            new_mask |= (uint16_t)(1U << i);
            reported++;
        } else if (was_active) {
            /* Emit explicit lift-off (Tip Switch = 0, In Range = 0) with last ID */
            slot[0] = 0x00U;
        }
    }
    out_report[1] = reported;
    st->prev_active_mask = new_mask;
    return DAGU_HX_HID_REPORT_BYTES;
}

#ifdef __cplusplus
}
#endif

#endif /* DAGU_TOUCH_HIMAX_H */

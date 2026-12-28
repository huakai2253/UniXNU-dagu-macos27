// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure-C Xiaomi Magnetic Keyboard Dock (Nanosic 803) & Dual Hall Lid Sensor Driver
 * for Xiaomi Pad 5 Pro 12.4 (dagu / 22081281AC, SM8250-AC).
 *
 * Wire protocol verified directly against LineageOS/android_kernel_xiaomi_sm8250
 * drivers/input/keyboard/nanosic_driver/nano_i2c.c & nano_macro.h:
 *   - Bus: QUPv3 SE2 I2C (0x00988000, Wrap0 S2), 7-bit address 0x4C
 *   - GPIOs: IRQ=83, RST=141, STATUS=46, VDD=127, SLEEP=155
 *   - Hall Lid Sensors: North=110, South=121 (active-low closed detection)
 *   - Read frame: 68 bytes starting with 0x57, byte[2] in {0x39, 0x4A, 0x5B, 0x6C}
 *   - Embedded HID sub-packets:
 *       0x05 (9B)  -> USB HID Keyboard (mod + 6-key rollover)
 *       0x06 (5B)  -> USB HID Consumer Control (Brightness/Volume/Media)
 *       0x02 (8B)  -> USB HID Mouse / Pointer
 *       0x19 (21B) -> Precision Touchpad multi-touch
 *       0x22 (16B) / 0x23 (32B) -> Vendor / dock telemetry
 *
 * Zero XNU kernel dependencies: builds identically in XNU IOKit and host tests.
 */
#ifndef DAGU_KEYBOARD_NANOSIC803_H
#define DAGU_KEYBOARD_NANOSIC803_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "DaguBoardHardware.h"
#include "DaguTlmmSm8250.h"
#include "DaguGeniBus.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NANOSIC_I2C_WRITE_LEN         66U
#define NANOSIC_I2C_READ_LEN          68U
#define NANOSIC_FRAME_MAGIC           0x57U

/* Sub-packet report IDs & exact wire sizes from nano_i2c.c */
#define NANOSIC_PKT_MOUSE             0x02U
#define NANOSIC_PKT_KEYBOARD          0x05U
#define NANOSIC_PKT_CONSUMER          0x06U
#define NANOSIC_PKT_TOUCHPAD          0x19U
#define NANOSIC_PKT_VENDOR16          0x22U
#define NANOSIC_PKT_VENDOR32          0x23U

#define NANOSIC_LEN_MOUSE             8U
#define NANOSIC_LEN_KEYBOARD          9U
#define NANOSIC_LEN_CONSUMER          5U
#define NANOSIC_LEN_TOUCHPAD          21U
#define NANOSIC_LEN_VENDOR16          16U
#define NANOSIC_LEN_VENDOR32          32U

/* Standard USB HID Consumer Control Usage IDs (16-bit LE at bytes [1..2] of 0x06 report) */
#define HID_CONSUMER_BRIGHTNESS_UP    0x006FU
#define HID_CONSUMER_BRIGHTNESS_DOWN  0x0070U
#define HID_CONSUMER_MUTE             0x00E2U
#define HID_CONSUMER_VOL_UP           0x00E9U
#define HID_CONSUMER_VOL_DOWN         0x00EAU

typedef struct dagu_nanosic_callbacks {
    void *ctx;
    void (*on_keyboard)(void *ctx, const uint8_t report[NANOSIC_LEN_KEYBOARD]);
    void (*on_consumer)(void *ctx, uint16_t usage_id, const uint8_t report[NANOSIC_LEN_CONSUMER]);
    void (*on_mouse)(void *ctx, const uint8_t report[NANOSIC_LEN_MOUSE]);
    void (*on_touchpad)(void *ctx, const uint8_t report[NANOSIC_LEN_TOUCHPAD]);
    void (*on_vendor)(void *ctx, const uint8_t *data, size_t len);
} dagu_nanosic_callbacks_t;

typedef struct dagu_nanosic_stats {
    uint32_t frames_ok;
    uint32_t frames_bad;
    uint32_t kbd_reports;
    uint32_t consumer_reports;
    uint32_t mouse_reports;
    uint32_t touchpad_reports;
    uint32_t vendor_reports;
    uint8_t  dock_attached;
    uint8_t  lid_closed;
} dagu_nanosic_stats_t;

static inline int
dagu_nanosic_valid_type_marker(uint8_t b2)
{
    return (b2 == 0x39U || b2 == 0x4AU || b2 == 0x5BU || b2 == 0x6CU) ? 1 : 0;
}

/* Parse a 68-byte Nanosic 803 I2C frame and dispatch all embedded HID sub-packets */
static inline int
dagu_nanosic_parse_frame(const uint8_t *buf, size_t len,
                         const dagu_nanosic_callbacks_t *cb,
                         dagu_nanosic_stats_t *st)
{
    if (!buf || len < 4U) {
        if (st) st->frames_bad++;
        return -1;
    }
    if (buf[0] != NANOSIC_FRAME_MAGIC || !dagu_nanosic_valid_type_marker(buf[2])) {
        if (st) st->frames_bad++;
        return -2;
    }

    size_t pos = 3U;
    int dispatched = 0;
    while (pos < len) {
        uint8_t tag = buf[pos];
        if (tag == 0x00U) break; /* zero-padded tail */

        if (tag == NANOSIC_PKT_KEYBOARD && pos + NANOSIC_LEN_KEYBOARD <= len) {
            if (cb && cb->on_keyboard) cb->on_keyboard(cb->ctx, buf + pos);
            if (st) st->kbd_reports++;
            pos += NANOSIC_LEN_KEYBOARD;
            dispatched++;
        } else if (tag == NANOSIC_PKT_CONSUMER && pos + NANOSIC_LEN_CONSUMER <= len) {
            uint16_t usage = (uint16_t)buf[pos + 1U] | ((uint16_t)buf[pos + 2U] << 8);
            if (cb && cb->on_consumer) cb->on_consumer(cb->ctx, usage, buf + pos);
            if (st) st->consumer_reports++;
            pos += NANOSIC_LEN_CONSUMER;
            dispatched++;
        } else if (tag == NANOSIC_PKT_MOUSE && pos + NANOSIC_LEN_MOUSE <= len) {
            if (cb && cb->on_mouse) cb->on_mouse(cb->ctx, buf + pos);
            if (st) st->mouse_reports++;
            pos += NANOSIC_LEN_MOUSE;
            dispatched++;
        } else if (tag == NANOSIC_PKT_TOUCHPAD && pos + NANOSIC_LEN_TOUCHPAD <= len) {
            if (cb && cb->on_touchpad) cb->on_touchpad(cb->ctx, buf + pos);
            if (st) st->touchpad_reports++;
            pos += NANOSIC_LEN_TOUCHPAD;
            dispatched++;
        } else if (tag == NANOSIC_PKT_VENDOR16 && pos + NANOSIC_LEN_VENDOR16 <= len) {
            if (cb && cb->on_vendor) cb->on_vendor(cb->ctx, buf + pos, NANOSIC_LEN_VENDOR16);
            if (st) st->vendor_reports++;
            pos += NANOSIC_LEN_VENDOR16;
            dispatched++;
        } else if (tag == NANOSIC_PKT_VENDOR32 && pos + NANOSIC_LEN_VENDOR32 <= len) {
            if (cb && cb->on_vendor) cb->on_vendor(cb->ctx, buf + pos, NANOSIC_LEN_VENDOR32);
            if (st) st->vendor_reports++;
            pos += NANOSIC_LEN_VENDOR32;
            dispatched++;
        } else {
            break; /* unknown/truncated trailing tag */
        }
    }

    if (dispatched > 0) {
        if (st) st->frames_ok++;
        return dispatched;
    }
    if (st) st->frames_bad++;
    return -3;
}

/* Power on Nanosic 803 dock controller GPIOs (VDD=127, SLEEP=155, RST=141, IRQ=83, STATUS=46) */
static inline int
dagu_nanosic_hw_init(const dagu_mmio_ops_t *mmio, dagu_nanosic_stats_t *st)
{
    if (!mmio) return -1;
    (void)dagu_tlmm_config_gpio(mmio, DAGU_KBD_VDD_GPIO,    1, SM8250_TLMM_PULL_NONE, 2U);
    (void)dagu_tlmm_config_gpio(mmio, DAGU_KBD_SLEEP_GPIO,  1, SM8250_TLMM_PULL_NONE, 2U);
    (void)dagu_tlmm_config_gpio(mmio, DAGU_KBD_RST_GPIO,    1, SM8250_TLMM_PULL_NONE, 2U);
    (void)dagu_tlmm_config_gpio(mmio, DAGU_KBD_IRQ_GPIO,    0, SM8250_TLMM_PULL_UP,   2U);
    (void)dagu_tlmm_config_irq(mmio, DAGU_KBD_IRQ_GPIO,    0, SM8250_TLMM_INTR_DETECT_NEG_EDGE);
    (void)dagu_tlmm_config_gpio(mmio, DAGU_KBD_STATUS_GPIO, 0, SM8250_TLMM_PULL_UP,   2U);
    (void)dagu_tlmm_config_gpio(mmio, DAGU_KBD_HALL_N_GPIO, 0, SM8250_TLMM_PULL_UP,   2U);
    (void)dagu_tlmm_config_gpio(mmio, DAGU_KBD_HALL_S_GPIO, 0, SM8250_TLMM_PULL_UP,   2U);

    (void)dagu_tlmm_set_value(mmio, DAGU_KBD_VDD_GPIO, 1);
    (void)dagu_tlmm_set_value(mmio, DAGU_KBD_SLEEP_GPIO, 1);
    (void)dagu_tlmm_set_value(mmio, DAGU_KBD_RST_GPIO, 0);
    if (mmio->delay_us) mmio->delay_us(mmio->ctx, 5000U);
    (void)dagu_tlmm_set_value(mmio, DAGU_KBD_RST_GPIO, 1);
    if (mmio->delay_us) mmio->delay_us(mmio->ctx, 10000U);

    int status_lv = dagu_tlmm_get_value(mmio, DAGU_KBD_STATUS_GPIO);
    if (st) st->dock_attached = (status_lv > 0) ? 1U : 0U;
    return 0;
}

/* Read dual Hall lid sensors (GPIO 110 North & 121 South): active-low -> lid closed */
static inline int
dagu_hall_read_lid_closed(const dagu_mmio_ops_t *mmio)
{
    if (!mmio) return 0;
    int hn = dagu_tlmm_get_value(mmio, DAGU_KBD_HALL_N_GPIO);
    int hs = dagu_tlmm_get_value(mmio, DAGU_KBD_HALL_S_GPIO);
    if (hn < 0 || hs < 0) return 0;
    return (hn == 0 || hs == 0) ? 1 : 0;
}

/* Read one 68-byte I2C frame from Nanosic 803 on QUPv3 SE2 (0x00988000, addr 0x4C) */
static inline int
dagu_nanosic_read_frame(const dagu_mmio_ops_t *mmio, uint8_t out_buf[NANOSIC_I2C_READ_LEN])
{
    if (!mmio || !out_buf) return -1;
    return dagu_geni_i2c_read(mmio, DAGU_KBD_I2C_BASE, DAGU_KBD_I2C_ADDR, out_buf, NANOSIC_I2C_READ_LEN);
}

#ifdef __cplusplus
}
#endif

#endif /* DAGU_KEYBOARD_NANOSIC803_H */

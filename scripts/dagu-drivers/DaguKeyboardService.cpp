// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC) Nanosic 803 Magnetic Keyboard Dock,
 * Dual Hall Lid Sensor & Media/Brightness Hotkey Service.
 *
 * Bridges:
 *   - QUPv3 Wrap0 SE2 I2C (0x00988000, addr 0x4C) -> USB HID Keyboard / Consumer / Touchpad
 *   - Dual Hall lid sensors (GPIO 110/121) -> automatic KTZ8866 backlight lid blank/restore
 *   - Consumer hotkeys -> live Dual KTZ8866 brightness +/- and Quad CS35L41 volume/mute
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
#include "DaguKeyboardNanosic803.h"

extern "C" {

extern const dagu_mmio_ops_t *dagu_board_get_mmio_ops(void);
extern uint64_t dagu_board_now_us(void);
extern int dagu_backlight_step_percent(int delta_pct);
extern int dagu_backlight_set_lid_closed(int closed);
extern int dagu_audio_adjust_volume_db(int delta_db);
extern int dagu_audio_toggle_mute(void);
extern void dagu_sched_notify_input(uint64_t now_us);

typedef int (*dagu_kbd_hid_sink_t)(void *ctx, uint8_t pkt_type, const uint8_t *report, size_t len);

static dagu_nanosic_stats_t g_kbd_stats = {};
static dagu_kbd_hid_sink_t  g_kbd_sink = nullptr;
static void                *g_kbd_sink_ctx = nullptr;
static uint8_t              g_last_lid_closed = 0U;
static uint32_t             g_kbd_dropped_no_sink = 0U;
static uint32_t             g_kbd_delivered_this_poll = 0U;

void
dagu_kbd_set_hid_sink(dagu_kbd_hid_sink_t sink, void *ctx)
{
    g_kbd_sink = sink;
    g_kbd_sink_ctx = ctx;
}

static void
kbd_on_keyboard(void *, const uint8_t report[NANOSIC_LEN_KEYBOARD])
{
    dagu_sched_notify_input(dagu_board_now_us());
    if (g_kbd_sink) {
        if (g_kbd_sink(g_kbd_sink_ctx, NANOSIC_PKT_KEYBOARD, report, NANOSIC_LEN_KEYBOARD) == 0) {
            g_kbd_delivered_this_poll++;
        }
    } else {
        g_kbd_dropped_no_sink++;
    }
}

static void
kbd_on_consumer(void *, uint16_t usage_id, const uint8_t report[NANOSIC_LEN_CONSUMER])
{
    int local_handled = 0;
    if (usage_id == HID_CONSUMER_BRIGHTNESS_UP) {
        (void)dagu_backlight_step_percent(+10); local_handled = 1;
    } else if (usage_id == HID_CONSUMER_BRIGHTNESS_DOWN) {
        (void)dagu_backlight_step_percent(-10); local_handled = 1;
    } else if (usage_id == HID_CONSUMER_VOL_UP) {
        (void)dagu_audio_adjust_volume_db(+3); local_handled = 1;
    } else if (usage_id == HID_CONSUMER_VOL_DOWN) {
        (void)dagu_audio_adjust_volume_db(-3); local_handled = 1;
    } else if (usage_id == HID_CONSUMER_MUTE) {
        (void)dagu_audio_toggle_mute(); local_handled = 1;
    }
    if (g_kbd_sink) {
        if (g_kbd_sink(g_kbd_sink_ctx, NANOSIC_PKT_CONSUMER, report, NANOSIC_LEN_CONSUMER) == 0) {
            g_kbd_delivered_this_poll++;
        }
    } else if (local_handled) {
        g_kbd_delivered_this_poll++;
    } else {
        g_kbd_dropped_no_sink++;
    }
}

static void
kbd_on_mouse(void *, const uint8_t report[NANOSIC_LEN_MOUSE])
{
    dagu_sched_notify_input(dagu_board_now_us());
    if (g_kbd_sink) {
        if (g_kbd_sink(g_kbd_sink_ctx, NANOSIC_PKT_MOUSE, report, NANOSIC_LEN_MOUSE) == 0) {
            g_kbd_delivered_this_poll++;
        }
    } else {
        g_kbd_dropped_no_sink++;
    }
}

static void
kbd_on_touchpad(void *, const uint8_t report[NANOSIC_LEN_TOUCHPAD])
{
    dagu_sched_notify_input(dagu_board_now_us());
    if (g_kbd_sink) {
        if (g_kbd_sink(g_kbd_sink_ctx, NANOSIC_PKT_TOUCHPAD, report, NANOSIC_LEN_TOUCHPAD) == 0) {
            g_kbd_delivered_this_poll++;
        }
    } else {
        g_kbd_dropped_no_sink++;
    }
}

int
dagu_kbd_poll_hall_lid(void)
{
    const dagu_mmio_ops_t *mmio = dagu_board_get_mmio_ops();
    int closed = dagu_hall_read_lid_closed(mmio);
    g_kbd_stats.lid_closed = static_cast<uint8_t>(closed);
    if (static_cast<uint8_t>(closed) != g_last_lid_closed) {
        g_last_lid_closed = static_cast<uint8_t>(closed);
        (void)dagu_backlight_set_lid_closed(closed);
    }
    return closed;
}

int
dagu_kbd_poll_once(int require_irq)
{
    const dagu_mmio_ops_t *mmio = dagu_board_get_mmio_ops();
    (void)dagu_kbd_poll_hall_lid();
    if (require_irq && dagu_tlmm_read_irq_status(mmio, DAGU_KBD_IRQ_GPIO) <= 0) {
        return 0;
    }
    uint8_t frame[NANOSIC_I2C_READ_LEN] = {};
    int rc = dagu_nanosic_read_frame(mmio, frame);
    (void)dagu_tlmm_clear_irq_status(mmio, DAGU_KBD_IRQ_GPIO);
    if (rc != 0) return rc;

    dagu_nanosic_callbacks_t cb = {
        nullptr, kbd_on_keyboard, kbd_on_consumer, kbd_on_mouse, kbd_on_touchpad, nullptr
    };
    g_kbd_delivered_this_poll = 0U;
    int parsed = dagu_nanosic_parse_frame(frame, sizeof(frame), &cb, &g_kbd_stats);
    if (parsed < 0) return parsed;
    if (parsed > 0 && g_kbd_delivered_this_poll == 0U) return -19; /* -ENODEV: no HID sink attached */
    return static_cast<int>(g_kbd_delivered_this_poll);
}

uint32_t dagu_kbd_dropped_no_sink(void) { return g_kbd_dropped_no_sink; }

int
dagu_kbd_service_start(int live, char *row_out, size_t row_cap)
{
    memset(&g_kbd_stats, 0, sizeof(g_kbd_stats));
    g_last_lid_closed = 0U;

    if (!live) {
        if (row_out && row_cap) {
            snprintf(
                row_out, row_cap,
                "kbd=nanosic803 live=0 se2=0x%llx addr=0x%02x irq=%u hall=%u/%u",
                (unsigned long long)DAGU_KBD_I2C_BASE, DAGU_KBD_I2C_ADDR,
                DAGU_KBD_IRQ_GPIO, DAGU_KBD_HALL_N_GPIO, DAGU_KBD_HALL_S_GPIO
            );
        }
        return 0;
    }

    const dagu_mmio_ops_t *mmio = dagu_board_get_mmio_ops();
    int clk_rc = dagu_clk_enable_qupv3_wrap0(mmio);
    int hw_rc  = dagu_nanosic_hw_init(mmio, &g_kbd_stats);
    int lid    = dagu_kbd_poll_hall_lid();

    if (row_out && row_cap) {
        snprintf(
            row_out, row_cap,
            "kbd=nanosic803 live=1 clk=%d rc=%d dock=%u lid=%s",
            clk_rc, hw_rc, static_cast<unsigned>(g_kbd_stats.dock_attached),
            lid ? "closed" : "open"
        );
    }
    return (clk_rc == 0 && hw_rc == 0) ? 0 : -1;
}

const dagu_nanosic_stats_t *
dagu_kbd_get_stats(void)
{
    return &g_kbd_stats;
}

} /* extern "C" */

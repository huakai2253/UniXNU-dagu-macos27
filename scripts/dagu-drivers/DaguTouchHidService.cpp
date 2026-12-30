// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC) Himax HX83121 -> macOS IOHIDDevice Service.
 *
 * Implements:
 *   - Complete 10-Finger Parallel USB HID Multi-Touch Digitizer Report Descriptor
 *     (Report ID 0x01, Contact Count + 10x 6-byte Finger Logical Collections = exact 62 bytes,
 *      matching DaguTouchHimax.h byte-for-byte for macOS IOHIDFamily)
 *   - QUPv3 Wrap0 SE4 clock keep-alive + GENI SPI (4 MHz, CPHA=1, CS=0) + TLMM GPIO 39/100
 *   - Zero static IOService global constructors (100% XNU IOKit safe):
 *       * Allocates IOWorkLoop + IOTimerEventSource dynamically on start() with a valid OSObject owner
 *       * Under IOHIDDevice hosts (IOHIDFamily / host harness), dynamically allocates DaguTouchHIDDevice
 *         and dispatches 62-byte reports via handleReport(); releases cleanly on stop()
 *       * Adaptive cadence (250 Hz active -> 120 Hz grace -> 50 ms IRQ idle) + live monotonic timestamps
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#if __has_include(<IOKit/hid/IOHIDDevice.h>)
#include <IOKit/hid/IOHIDDevice.h>
#define DAGU_HAS_IOHIDDEVICE_HEADER 1
#else
#define DAGU_HAS_IOHIDDEVICE_HEADER 0
#endif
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
#include "DaguTouchHimax.h"
#include "DaguDynamicScheduler.h"

extern "C" {
extern const dagu_mmio_ops_t *dagu_board_get_mmio_ops(void);
extern uint64_t dagu_board_now_us(void);
extern void dagu_sched_notify_input(uint64_t now_us);
typedef int (*dagu_hid_report_sink_t)(void *ctx, const uint8_t *report, size_t len);
}

/*
 * Standard USB HID Multi-Touch Digitizer Descriptor (Report ID 0x01, exact 62-byte Input Report):
 *   Byte 0:      Report ID = 0x01
 *   Byte 1:      Contact Count (0..10) -> 8 bits (1 byte)
 *   Bytes 2..61: 10 parallel Finger Logical Collections x 6 bytes each = 60 bytes:
 *       [0] bit0=TipSwitch (1b), bit1=InRange (1b), bits2..7=ConstPadding (6b) -> 1 byte
 *       [1] Contact Identifier (0..9)                                          -> 1 byte
 *       [2..3] X (uint16 LE, 0..2559)                                          -> 2 bytes
 *       [4..5] Y (uint16 LE, 0..2559)                                          -> 2 bytes
 * Total Input Report = 1 (ID) + 1 (Count) + 10 * 6 = 62 bytes == DAGU_HX_HID_REPORT_BYTES.
 */
#define DAGU_HID_FINGER_COLLECTION_BYTES \
    0x05, 0x0D,        /*   Usage Page (Digitizers) */ \
    0x09, 0x22,        /*   Usage (Finger) */ \
    0xA1, 0x02,        /*   Collection (Logical) */ \
    0x09, 0x42,        /*     Usage (Tip Switch) */ \
    0x09, 0x32,        /*     Usage (In Range) */ \
    0x15, 0x00,        /*     Logical Minimum (0) */ \
    0x25, 0x01,        /*     Logical Maximum (1) */ \
    0x75, 0x01,        /*     Report Size (1) */ \
    0x95, 0x02,        /*     Report Count (2) */ \
    0x81, 0x02,        /*     Input (Data,Var,Abs) */ \
    0x75, 0x06,        /*     Report Size (6) - padding */ \
    0x95, 0x01,        /*     Report Count (1) */ \
    0x81, 0x03,        /*     Input (Const,Var,Abs) */ \
    0x09, 0x51,        /*     Usage (Contact Identifier) */ \
    0x75, 0x08,        /*     Report Size (8) */ \
    0x95, 0x01,        /*     Report Count (1) */ \
    0x25, 0x09,        /*     Logical Maximum (9) */ \
    0x81, 0x02,        /*     Input (Data,Var,Abs) */ \
    0x05, 0x01,        /*     Usage Page (Generic Desktop) */ \
    0x09, 0x30,        /*     Usage (X) */ \
    0x15, 0x00,        /*     Logical Minimum (0) */ \
    0x26, 0x3F, 0x06,  /*     Logical Maximum (1599: native 1600px width) */ \
    0x75, 0x10,        /*     Report Size (16) */ \
    0x95, 0x01,        /*     Report Count (1) */ \
    0x81, 0x02,        /*     Input (Data,Var,Abs) */ \
    0x09, 0x31,        /*     Usage (Y) */ \
    0x15, 0x00,        /*     Logical Minimum (0) */ \
    0x26, 0xFF, 0x09,  /*     Logical Maximum (2559: native 2560px height) */ \
    0x75, 0x10,        /*     Report Size (16) */ \
    0x95, 0x01,        /*     Report Count (1) */ \
    0x81, 0x02,        /*     Input (Data,Var,Abs) */ \
    0xC0               /*   End Collection */

static const uint8_t kDaguTouchHidReportDescriptor[] = {
    0x05, 0x0D,        /* Usage Page (Digitizers) */
    0x09, 0x04,        /* Usage (Touch Screen) */
    0xA1, 0x01,        /* Collection (Application) */
    0x85, 0x01,        /*   Report ID (1) */
    0x09, 0x54,        /*   Usage (Contact Count) */
    0x15, 0x00,        /*   Logical Minimum (0) */
    0x25, 0x0A,        /*   Logical Maximum (10) */
    0x75, 0x08,        /*   Report Size (8) */
    0x95, 0x01,        /*   Report Count (1) */
    0x81, 0x02,        /*   Input (Data,Var,Abs) */
    /* 10 parallel Finger Logical Collections (10 * 6 = 60 bytes) */
    DAGU_HID_FINGER_COLLECTION_BYTES,
    DAGU_HID_FINGER_COLLECTION_BYTES,
    DAGU_HID_FINGER_COLLECTION_BYTES,
    DAGU_HID_FINGER_COLLECTION_BYTES,
    DAGU_HID_FINGER_COLLECTION_BYTES,
    DAGU_HID_FINGER_COLLECTION_BYTES,
    DAGU_HID_FINGER_COLLECTION_BYTES,
    DAGU_HID_FINGER_COLLECTION_BYTES,
    DAGU_HID_FINGER_COLLECTION_BYTES,
    DAGU_HID_FINGER_COLLECTION_BYTES,
    0x05, 0x0D,        /*   Usage Page (Digitizers) */
    0x09, 0x55,        /*   Usage (Contact Count Maximum) */
    0x25, 0x0A,        /*   Logical Maximum (10) */
    0x75, 0x08,        /*   Report Size (8) */
    0x95, 0x01,        /*   Report Count (1) */
    0xB1, 0x02,        /*   Feature (Data,Var,Abs) */
    0xC0,              /* End Collection */
};

static dagu_hx_hid_state_t    g_touch_hid_st = {};
static uint32_t               g_touch_icid = 0U;
static uint32_t               g_touch_reports_emitted = 0U;
static uint64_t               g_touch_last_contact_us = 0U;
static uint32_t               g_touch_poll_us = DAGU_TOUCH_POLL_IDLE_US;
static dagu_hid_report_sink_t g_touch_sink = nullptr;
static void                  *g_touch_sink_ctx = nullptr;

extern "C" int dagu_touch_hid_poll_at(int require_irq, uint64_t now_us);

/*
 * Dynamic IOHIDDevice (only under IOHIDFamily / host test stubs) — NEVER a global static IOService.
 * Inside core XNU builds without IOHIDFamily headers, uses plain POD state + IOService::getResourceService()
 * as the OSObject owner for IOWorkLoop/IOTimerEventSource (zero static constructors, zero OSMetaClass errors).
 */
#if DAGU_HAS_IOHIDDEVICE_HEADER && defined(HOST_XNU_IOKIT_HID_IOHIDDEVICE_H)
class DaguTouchHIDDevice final : public IOHIDDevice {
    uint32_t reports_dispatched_ = 0U;
public:
    IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const override {
        if (!descriptor) return kIOReturnError;
        *descriptor = IOMemoryDescriptor::withAddress(
            const_cast<uint8_t *>(kDaguTouchHidReportDescriptor),
            sizeof(kDaguTouchHidReportDescriptor),
            kIODirectionOut
        );
        return *descriptor ? kIOReturnSuccess : kIOReturnNoMemory;
    }
    int dispatchReport(const uint8_t *report, size_t len) {
        if (!report || len == 0U) return -1;
        IOMemoryDescriptor *md = IOMemoryDescriptor::withAddress(
            const_cast<uint8_t *>(report), static_cast<IOByteCount>(len), kIODirectionOut
        );
        if (!md) return -2;
        IOReturn kr = handleReport(md);
        md->release();
        if (kr == kIOReturnSuccess) {
            reports_dispatched_++;
            return 0;
        }
        return -3;
    }
    uint32_t dispatchedCount() const { return reports_dispatched_; }
};
static DaguTouchHIDDevice *g_touch_hid_dev = nullptr;
#endif

struct DaguTouchWorkLoopState {
    IOWorkLoop         *work_loop;
    IOTimerEventSource *poll_timer;
    uint32_t            ticks;
    uint32_t            dispatched;
    uint32_t            dropped_no_sink;
    int                 running;
};

static DaguTouchWorkLoopState g_touch_wl = { nullptr, nullptr, 0U, 0U, 0U, 0 };

static void
dagu_touch_on_timer(OSObject *owner, IOTimerEventSource *sender)
{
    (void)owner;
    if (!g_touch_wl.running) return;
    g_touch_wl.ticks++;
    int rc = dagu_touch_hid_poll_at(1, dagu_board_now_us());
    if (rc == -19) {
        g_touch_wl.dropped_no_sink++;
        if (g_touch_wl.dropped_no_sink == 1U) {
            IOLog("DaguTouch: HX83121 touch report dropped (-ENODEV: no IOHIDDevice sink attached)\n");
        }
    }
    if (sender && g_touch_wl.running) {
        (void)sender->setTimeoutUS(g_touch_poll_us);
    }
}

static int
dagu_touch_default_sink(void *ctx, const uint8_t *report, size_t len)
{
    (void)ctx;
    if (!report || len == 0U) return -1;
#if DAGU_HAS_IOHIDDEVICE_HEADER && defined(HOST_XNU_IOKIT_HID_IOHIDDEVICE_H)
    if (g_touch_hid_dev) {
        int rc = g_touch_hid_dev->dispatchReport(report, len);
        if (rc == 0) g_touch_wl.dispatched++;
        return rc;
    }
#endif
    /* No fake-success fallback: require a registered HID sink or IOHIDDevice instance. */
    return -19;
}

static int
dagu_touch_wl_start(void)
{
    if (g_touch_wl.running) return 1;
    g_touch_wl.work_loop = IOWorkLoop::workLoop();
    if (!g_touch_wl.work_loop) return 0;

    OSObject *owner = nullptr;
#if DAGU_HAS_IOHIDDEVICE_HEADER && defined(HOST_XNU_IOKIT_HID_IOHIDDEVICE_H)
    g_touch_hid_dev = new DaguTouchHIDDevice();
    owner = g_touch_hid_dev;
#else
    owner = IOService::getResourceService();
    if (!owner) owner = g_touch_wl.work_loop;
#endif
    g_touch_wl.poll_timer = IOTimerEventSource::timerEventSource(owner, &dagu_touch_on_timer);
    if (!g_touch_wl.poll_timer) {
        g_touch_wl.work_loop->release();
        g_touch_wl.work_loop = nullptr;
#if DAGU_HAS_IOHIDDEVICE_HEADER && defined(HOST_XNU_IOKIT_HID_IOHIDDEVICE_H)
        delete g_touch_hid_dev;
        g_touch_hid_dev = nullptr;
#endif
        return 0;
    }
    if (g_touch_wl.work_loop->addEventSource(g_touch_wl.poll_timer) != kIOReturnSuccess) {
        g_touch_wl.poll_timer->release();
        g_touch_wl.work_loop->release();
        g_touch_wl.poll_timer = nullptr;
        g_touch_wl.work_loop = nullptr;
#if DAGU_HAS_IOHIDDEVICE_HEADER && defined(HOST_XNU_IOKIT_HID_IOHIDDEVICE_H)
        delete g_touch_hid_dev;
        g_touch_hid_dev = nullptr;
#endif
        return 0;
    }
    g_touch_wl.running = 1;
    (void)g_touch_wl.poll_timer->setTimeoutUS(g_touch_poll_us);
    return 1;
}

static void
dagu_touch_wl_stop(void)
{
    g_touch_wl.running = 0;
    if (g_touch_wl.poll_timer) {
        g_touch_wl.poll_timer->cancelTimeout();
        if (g_touch_wl.work_loop) (void)g_touch_wl.work_loop->removeEventSource(g_touch_wl.poll_timer);
        g_touch_wl.poll_timer->release();
        g_touch_wl.poll_timer = nullptr;
    }
    if (g_touch_wl.work_loop) {
        g_touch_wl.work_loop->release();
        g_touch_wl.work_loop = nullptr;
    }
#if DAGU_HAS_IOHIDDEVICE_HEADER && defined(HOST_XNU_IOKIT_HID_IOHIDDEVICE_H)
    delete g_touch_hid_dev;
    g_touch_hid_dev = nullptr;
#endif
}

extern "C" {

const uint8_t *
dagu_touch_hid_get_descriptor(size_t *out_len)
{
    if (out_len) *out_len = sizeof(kDaguTouchHidReportDescriptor);
    return kDaguTouchHidReportDescriptor;
}

void
dagu_touch_hid_set_sink(dagu_hid_report_sink_t sink, void *ctx)
{
    g_touch_sink = sink;
    g_touch_sink_ctx = ctx;
}

static int
touch_spi_xfer(void *ctx, const uint8_t *tx, uint8_t *rx, size_t len)
{
    return dagu_geni_spi_xfer(static_cast<const dagu_mmio_ops_t *>(ctx), DAGU_TOUCH_SPI_BASE, tx, rx, len);
}

static void
touch_set_rst(void *ctx, int high)
{
    const dagu_mmio_ops_t *mmio = static_cast<const dagu_mmio_ops_t *>(ctx);
    (void)dagu_tlmm_config_gpio(mmio, DAGU_TOUCH_RST_GPIO, 1, SM8250_TLMM_PULL_NONE, 2U);
    (void)dagu_tlmm_set_value(mmio, DAGU_TOUCH_RST_GPIO, high);
}

static void
touch_delay_ms(void *ctx, uint32_t ms)
{
    const dagu_mmio_ops_t *mmio = static_cast<const dagu_mmio_ops_t *>(ctx);
    if (mmio && mmio->delay_us) mmio->delay_us(mmio->ctx, ms * 1000U);
    else IOSleep(ms);
}

int
dagu_touch_hid_start(int live, int rot_deg, char *row_out, size_t row_cap)
{
    dagu_hx_orientation_t rot = (rot_deg == 90) ? DAGU_HX_ROT_90 :
                                (rot_deg == 180) ? DAGU_HX_ROT_180 :
                                (rot_deg == 270) ? DAGU_HX_ROT_270 : DAGU_HX_ROT_0;
    dagu_touch_wl_stop();
    memset(&g_touch_hid_st, 0, sizeof(g_touch_hid_st));
    g_touch_hid_st.orientation = rot;
    g_touch_icid = 0U;
    g_touch_reports_emitted = 0U;
    g_touch_last_contact_us = 0U;
    g_touch_wl.ticks = 0U;
    g_touch_wl.dispatched = 0U;
    g_touch_wl.dropped_no_sink = 0U;
    g_touch_poll_us = DAGU_TOUCH_POLL_IDLE_US;

    if (!live) {
        if (row_out && row_cap) {
            snprintf(
                row_out, row_cap,
                "touch=hx83121 live=0 spi=0x%llx irq=%u rst=%u rot=%u hid_desc=%uB hid_rep=%uB",
                (unsigned long long)DAGU_TOUCH_SPI_BASE,
                DAGU_TOUCH_IRQ_GPIO, DAGU_TOUCH_RST_GPIO,
                static_cast<unsigned>(rot) * 90U,
                static_cast<unsigned>(sizeof(kDaguTouchHidReportDescriptor)),
                static_cast<unsigned>(DAGU_HX_HID_REPORT_BYTES)
            );
        }
        return 0;
    }

    const dagu_mmio_ops_t *mmio = dagu_board_get_mmio_ops();
    int clk_rc = dagu_clk_enable_qupv3_wrap0(mmio);
    (void)dagu_tlmm_config_gpio(mmio, DAGU_TOUCH_IRQ_GPIO, 0, SM8250_TLMM_PULL_UP, 2U);
    (void)dagu_tlmm_config_irq(mmio, DAGU_TOUCH_IRQ_GPIO, 0, SM8250_TLMM_INTR_DETECT_NEG_EDGE);
    (void)dagu_geni_spi_configure(mmio, DAGU_TOUCH_SPI_BASE, DAGU_TOUCH_SPI_CS, DAGU_TOUCH_SPI_CPHA, 0, 8U);

    dagu_hx_spi_ops_t ops = { const_cast<dagu_mmio_ops_t *>(mmio), touch_spi_xfer, touch_set_rst, touch_delay_ms };
    int rc = dagu_hx_probe(&ops, &g_touch_icid);
    int hid_started = 0;
    if (rc == 0) {
        if (!g_touch_sink) {
            g_touch_sink = dagu_touch_default_sink;
            g_touch_sink_ctx = nullptr;
        }
        hid_started = dagu_touch_wl_start();
    }
    int has_hid_sink = (g_touch_sink && g_touch_sink != dagu_touch_default_sink) ? 1 : 0;
#if DAGU_HAS_IOHIDDEVICE_HEADER && defined(HOST_XNU_IOKIT_HID_IOHIDDEVICE_H)
    if (g_touch_hid_dev) has_hid_sink = 1;
#endif
    if (row_out && row_cap) {
        snprintf(
            row_out, row_cap,
            "touch=hx83121 live=1 clk=%d rc=%d icid=0x%08x rot=%u hid=%uB wl=%d hid_sink=%d",
            clk_rc, rc, g_touch_icid, static_cast<unsigned>(rot) * 90U,
            static_cast<unsigned>(DAGU_HX_HID_REPORT_BYTES), hid_started, has_hid_sink
        );
    }
    return rc;
}

void
dagu_touch_hid_stop(void)
{
    dagu_touch_wl_stop();
    if (g_touch_sink == dagu_touch_default_sink) {
        g_touch_sink = nullptr;
        g_touch_sink_ctx = nullptr;
    }
}

/* Poll one interrupt/frame cycle and push the 62-byte HID report + trigger GPU/CPU input boost. */
int
dagu_touch_hid_poll_at(int require_irq, uint64_t now_us)
{
    const dagu_mmio_ops_t *mmio = dagu_board_get_mmio_ops();
    if (require_irq && dagu_tlmm_read_irq_status(mmio, DAGU_TOUCH_IRQ_GPIO) <= 0) {
        g_touch_poll_us = dagu_touch_recommended_poll_us(0U, now_us, g_touch_last_contact_us);
        return 0;
    }
    dagu_hx_spi_ops_t ops = { const_cast<dagu_mmio_ops_t *>(mmio), touch_spi_xfer, touch_set_rst, touch_delay_ms };
    dagu_hx_frame_t frame;
    int rc = dagu_hx_read_event_frame(&ops, &frame);
    (void)dagu_tlmm_clear_irq_status(mmio, DAGU_TOUCH_IRQ_GPIO);
    if (rc != 0) return rc;

    uint8_t report[DAGU_HX_HID_REPORT_BYTES];
    size_t rlen = dagu_hx_build_hid_report(&g_touch_hid_st, &frame, report);
    if (rlen == 0U) return -4;

    if (report[1] > 0U) {
        g_touch_last_contact_us = now_us;
        dagu_sched_notify_input(now_us);
    }
    g_touch_poll_us = dagu_touch_recommended_poll_us(report[1], now_us, g_touch_last_contact_us);

    g_touch_reports_emitted++;
    if (g_touch_sink) {
        return g_touch_sink(g_touch_sink_ctx, report, rlen);
    }
    return 1;
}

int
dagu_touch_hid_poll_once(int require_irq)
{
    return dagu_touch_hid_poll_at(require_irq, dagu_board_now_us());
}

int
dagu_touch_set_orientation(int rot_deg)
{
    g_touch_hid_st.orientation = (rot_deg == 90) ? DAGU_HX_ROT_90 :
                                 (rot_deg == 180) ? DAGU_HX_ROT_180 :
                                 (rot_deg == 270) ? DAGU_HX_ROT_270 : DAGU_HX_ROT_0;
    return 0;
}

uint32_t dagu_touch_hid_poll_interval_us(void)  { return g_touch_poll_us; }
uint32_t dagu_touch_hid_reports_emitted(void)   { return g_touch_reports_emitted; }
int      dagu_touch_hid_workloop_running(void)  { return g_touch_wl.running; }
uint32_t dagu_touch_hid_dispatched_count(void)  { return g_touch_wl.dispatched; }

void
dagu_touch_hid_fire_timer_for_test(void)
{
#if defined(HOST_XNU_IOKIT_IOTIMEREVENTSOURCE_H)
    if (g_touch_wl.poll_timer) {
        g_touch_wl.poll_timer->fireForTest();
    }
#endif
}

} /* extern "C" */

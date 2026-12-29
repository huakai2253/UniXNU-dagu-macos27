// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Unified Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC) macOS 27.3 Hardware Driver Hub.
 *
 * Coordinates XNU non-cacheable MMIO mapping (SM8250 GCC, GPU_CC, KGSL, GMU, SMMU, RSCC,
 * PDC, EPSS, TSENS, TLMM, QUPv3 GENI, DWC3, PCIe0), QUPv3 Wrap0/1/2 clock keep-alive,
 * BootProgress 1600x2560 on-panel live diagnostics, per-module hardware isolation boot-args,
 * and delegates live bring-up across all 8 board services:
 *   1. DaguGpuProbe.cpp         -> Adreno 650 + GMU + ArmSmmu4K + EPSS/TSENS DVFS + Metal
 *   2. DaguTouchHidService.cpp  -> Himax HX83121 SPI Touch -> IOHIDDevice + IOWorkLoop
 *   3. DaguBacklightService.cpp -> Dual KTZ8866A/B Runtime Backlight + Unified Orientation
 *   4. DaguKeyboardService.cpp  -> Nanosic 803 Magnetic Keyboard Dock + Dual Hall Lid Sensor
 *   5. DaguWirelessService.cpp  -> QCA6390 Wi-Fi 6 (PCIe0/MHI) + BT 5.2 (SE5 UART + DAGUBTFW)
 *   6. DaguAudioService.cpp     -> Quad CS35L41 + LPASS Tertiary TDM PCM + IOAudio2
 *   7. DaguUsbCService.cpp      -> Synopsys DWC3 xHCI Host + Parade PS5169 Redriver
 *   8. DaguPowerService.cpp     -> Dual TI BQ27Z561 10,000 mAh Pack -> IOPMPowerSource
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <IOKit/IOWorkLoop.h>
#include <IOKit/IOTimerEventSource.h>
#include <libkern/OSAtomic.h>
#if !defined(HOST_XNU_IOKIT_IOSERVICE_H) && __has_include(<IOKit/IOMessage.h>) && \
    __has_include(<IOKit/IOUserClient.h>) && \
    __has_include(<libkern/c++/OSDictionary.h>) && __has_include(<libkern/c++/OSData.h>) && \
    __has_include(<libkern/c++/OSNumber.h>)
#include <IOKit/IOMessage.h>
#include <IOKit/IOUserClient.h>
#include <libkern/c++/OSDictionary.h>
#include <libkern/c++/OSData.h>
#include <libkern/c++/OSNumber.h>
#if __has_include(<kern/task.h>)
#include <kern/task.h>
#endif
#define DAGU_HAS_REAL_IOREGISTRY 1
#else
#define DAGU_HAS_REAL_IOREGISTRY 0
#endif
#if __has_include(<kern/clock.h>)
#include <kern/clock.h>
#define DAGU_HAS_KERN_CLOCK 1
#else
#define DAGU_HAS_KERN_CLOCK 0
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
#include "DaguDynamicScheduler.h"
#include "DaguBatteryBq27z561.h"

extern "C" {

extern int PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_arg);
/* Weak-linked on-panel diagnostic renderer from scripts/dagu-boot-progress/BootProgress.c */
extern void boot_progress_stage(const char *msg) __attribute__((weak_import));

/* Sibling C++ service entry points (compiled into libDaguDrivers.a) */
extern void dagu_sched_init_all(void);
extern void dagu_sched_set_hw_live(int gpu_live, int cpu_live);
extern void dagu_orientation_init_degrees(int rot_deg);
extern int      dagu_gpu_probe_run(int live, uint8_t initial_perf_idx, char *row_out, size_t row_cap);
extern void     dagu_gpu_register_firmware(const dagu_gpu_fw_bundle_t *fw);
extern uint32_t dagu_gpu_dvfs_current_mhz(void);
extern int      dagu_gpu_dvfs_is_gx_collapsed(void);
extern int32_t  dagu_sched_read_die_temp_mc(void);
extern uint32_t dagu_sched_thermal_pressure_level(void);
extern void     dagu_sched_set_low_power_mode(int lpm);
extern void     dagu_sched_set_background_only(int bg_only);
extern int      dagu_backlight_current_percent(void);
extern int      dagu_backlight_is_lid_closed(void);
extern int      dagu_bt_register_bundle(const uint8_t *bundle_bytes, size_t bundle_len);
extern const dagu_battery_pack_t *dagu_power_get_snapshot(void);
extern int      dagu_board_ingest_firmware_blob(const char *name, const uint8_t *data, size_t len);
static void     dagu_board_sync_ioregistry_telemetry(void);
extern int dagu_touch_hid_start(int live, int rot_deg, char *row_out, size_t row_cap);
extern int dagu_backlight_service_start(int live, int default_pct, char *row_out, size_t row_cap);
extern int dagu_kbd_service_start(int live, char *row_out, size_t row_cap);
extern int dagu_audio_service_start(int live, int rot_deg, char *row_out, size_t row_cap);
extern int dagu_wifi_service_start(int live, uint64_t amss_dma_phys, uint32_t amss_bytes, char *row_out, size_t row_cap);
extern int dagu_bt_service_start(int live, const uint8_t *rampatch_tlv, size_t rampatch_len,
                                 const uint8_t *nvm_tlv, size_t nvm_len, char *row_out, size_t row_cap);
extern int dagu_usbc_service_start(int live, char *row_out, size_t row_cap);
extern int dagu_power_service_start(int live, char *row_out, size_t row_cap);
extern int dagu_kbd_poll_once(int require_irq);
extern int dagu_kbd_poll_hall_lid(void);
extern uint32_t dagu_audio_service_poll_faults(void);
extern int dagu_power_service_poll(void);
extern uint32_t dagu_gpu_dvfs_update(uint64_t now_us, uint32_t busy_us, uint32_t window_us,
                                     uint32_t last_frame_us, int32_t temp_mc);
extern void dagu_cpu_sched_update(uint64_t now_us, uint32_t silver_u, uint32_t gold_u,
                                  uint32_t prime_u, int32_t temp_mc,
                                  uint32_t *silver_mhz, uint32_t *gold_mhz, uint32_t *prime_mhz);
extern void dagu_touch_hid_stop(void);

/* Exported kernel telemetry rows (11 rows painted to serial + BootProgress panel) */
char dagu_sched_row[160]     = "sched=unprobed";
char dagu_clk_row[160]       = "clk=unprobed";
char dagu_gpu_row[160]       = "gpu=unprobed";
char dagu_touch_row[160]     = "touch=unprobed";
char dagu_backlight_row[160] = "backlight=unprobed";
char dagu_kbd_row[160]       = "kbd=unprobed";
char dagu_wifi_row[160]      = "wifi=unprobed";
char dagu_bt_row[160]        = "bt=unprobed";
char dagu_audio_row[160]     = "audio=unprobed";
char dagu_usbc_row[160]      = "usbc=unprobed";
char dagu_power_row[160]     = "power=unprobed";

static volatile uint32_t      g_dagu_drivers_probed = 0U;
static int                    g_dagu_live_gpu       = 0;
static int                    g_dagu_live_bt        = 0;
static const dagu_mmio_ops_t *g_override_mmio       = nullptr;
static void (*g_panel_sink)(const char *line)       = nullptr;
static uint32_t               g_panel_lines_emitted = 0U;
static uint64_t               g_test_now_us         = 1000000ULL;
static int                    g_test_now_override   = 0;
static int                    g_dagu_perf_mode      = 0;
typedef int (*dagu_cpu_tick_sampler_fn)(void *ctx, uint64_t active_ticks[DAGU_EPSS_CLUSTER_COUNT],
                                        uint64_t total_ticks[DAGU_EPSS_CLUSTER_COUNT]);
static dagu_cpu_tick_sampler_fn g_cpu_tick_sampler  = nullptr;
static void                    *g_cpu_sampler_ctx   = nullptr;
static dagu_cpu_load_tracker_t  g_cpu_load_tracker  = {};
/* Optional weak-linked Adreno submit diagnostic toggle (0 = fast path, 1 = diagnostic IB/coherence log) */
extern volatile uint32_t native_adreno_diag_enabled __attribute__((weak_import));
/* Optional weak-linked XNU scheduler load average (`bsd/kern/kern_synch.c`: struct loadavg averunnable, FSCALE=2048) */
struct dagu_xnu_loadavg {
    uint32_t ldavg[3];
    long     fscale;
};
extern struct dagu_xnu_loadavg averunnable __attribute__((weak_import));

/* Unified Board Periodic Runtime Loop (zero static C++ constructors, POD state only):
 *   16 ms  (every 1 tick)  -> Nanosic 803 keyboard IRQ + GPU/CPU dynamic DVFS (TSENS + KGSL busy)
 *   192 ms (every 12 ticks)-> Dual Hall lid sensor + Quad CS35L41 fatal speaker fault protection
 *   2000 ms (every 125)    -> Dual TI BQ27Z561 10,000 mAh battery refresh */
#define DAGU_BOARD_TICK_US    16000U
struct DaguBoardPeriodicState {
    IOWorkLoop         *work_loop;
    IOTimerEventSource *timer;
    uint32_t            ticks;
    uint32_t            hall_polls;
    uint32_t            audio_fault_polls;
    uint32_t            battery_polls;
    uint32_t            dvfs_ticks;
    uint32_t            last_gpu_busy_cycles;
    int                 running;
    int                 en_gpu;
    int                 en_cpu;
    int                 en_kbd;
    int                 en_audio;
    int                 en_power;
};
static DaguBoardPeriodicState g_board_periodic = {};

extern const dagu_mmio_ops_t *dagu_board_get_mmio_ops(void);
extern uint64_t dagu_board_now_us(void);

static void
dagu_board_on_periodic_tick(OSObject *owner, IOTimerEventSource *sender)
{
    (void)owner;
    if (!g_board_periodic.running) return;
    g_board_periodic.ticks++;
    uint64_t now_us = dagu_board_now_us();

    /* 16 ms: keyboard IRQ + live TSENS/KGSL dynamic GPU DVFS & 3-cluster EPSS CPU scheduler */
    if (g_board_periodic.en_kbd) {
        (void)dagu_kbd_poll_once(1);
    }
    if (g_board_periodic.en_gpu || g_board_periodic.en_cpu) {
        uint32_t cur_cycles = dagu_gpu_read_busy_cycles(dagu_board_get_mmio_ops());
        uint32_t delta = cur_cycles - g_board_periodic.last_gpu_busy_cycles;
        g_board_periodic.last_gpu_busy_cycles = cur_cycles;
        /* Convert GPU cycles using ACTUAL current GPU OPP frequency (305..670 MHz) instead of fixed 500 MHz */
        uint32_t cur_gpu_mhz = dagu_gpu_dvfs_current_mhz();
        uint32_t busy_us = dagu_gpu_cycles_to_busy_us(delta, cur_gpu_mhz, DAGU_BOARD_TICK_US);
        uint32_t frame_us = (busy_us * DAGU_NATIVE_FRAME_BUDGET_US) / DAGU_BOARD_TICK_US;
        if (g_board_periodic.en_gpu) {
            (void)dagu_gpu_dvfs_update(now_us, busy_us, DAGU_BOARD_TICK_US, frame_us, DAGU_TEMP_READ_HW);
        }
        if (g_board_periodic.en_cpu) {
            uint32_t gpu_load_pct = (busy_us * 100U) / DAGU_BOARD_TICK_US;
            uint32_t util[DAGU_EPSS_CLUSTER_COUNT] = { 0U, 0U, 0U };
            uint64_t active_t[DAGU_EPSS_CLUSTER_COUNT] = { 0ULL, 0ULL, 0ULL };
            uint64_t total_t[DAGU_EPSS_CLUSTER_COUNT]  = { 0ULL, 0ULL, 0ULL };
            if (g_cpu_tick_sampler && g_cpu_tick_sampler(g_cpu_sampler_ctx, active_t, total_t) == 0) {
                dagu_cpu_load_tracker_sample(&g_cpu_load_tracker, active_t, total_t, util);
            } else if (&averunnable != nullptr && averunnable.ldavg[0] > 0U) {
                /* XNU averunnable.ldavg[0] is fixed-point (fscale=2048): 1 runnable thread -> full Prime/Gold headroom */
                uint32_t scale = (averunnable.fscale > 0L) ? static_cast<uint32_t>(averunnable.fscale) : 2048U;
                uint32_t load_pct = static_cast<uint32_t>((static_cast<uint64_t>(averunnable.ldavg[0]) * 100ULL) / scale);
                if (load_pct > 100U) load_pct = 100U;
                util[0] = (load_pct > 35U) ? load_pct : 35U;
                util[1] = (load_pct > 45U) ? load_pct : 45U;
                util[2] = (load_pct > 30U) ? load_pct : 30U;
            } else {
                /* Responsive non-starving fallback when neither PMU sampler nor XNU avenrun is linked:
                 * perf mode keeps big cores ready for pure-CPU bursts (70/80%) instead of starving at 20-30%. */
                util[0] = g_dagu_perf_mode ? 60U : 40U;
                util[1] = g_dagu_perf_mode ? 75U : 50U;
                util[2] = g_dagu_perf_mode ? 80U : 45U;
            }
            /* Fold compositor GPU pressure as an upper bound so heavy UI frames keep CPU ahead of GPU */
            if (gpu_load_pct > util[0]) util[0] = gpu_load_pct;
            if (gpu_load_pct > util[1]) util[1] = gpu_load_pct;
            if (gpu_load_pct > util[2]) util[2] = gpu_load_pct;
            dagu_cpu_sched_update(now_us, util[0], util[1], util[2], DAGU_TEMP_READ_HW,
                                  nullptr, nullptr, nullptr);
        }
        g_board_periodic.dvfs_ticks++;
    }

    /* ~192 ms: dual Hall lid sensor + Quad CS35L41 fatal fault monitor */
    if ((g_board_periodic.ticks % 12U) == 0U) {
        if (g_board_periodic.en_kbd) {
            (void)dagu_kbd_poll_hall_lid();
            g_board_periodic.hall_polls++;
        }
        if (g_board_periodic.en_audio) {
            (void)dagu_audio_service_poll_faults();
            g_board_periodic.audio_fault_polls++;
        }
        dagu_board_sync_ioregistry_telemetry();
    }

    /* 2000 ms: dual TI BQ27Z561 battery snapshot refresh */
    if ((g_board_periodic.ticks % 125U) == 0U) {
        if (g_board_periodic.en_power) {
            (void)dagu_power_service_poll();
            g_board_periodic.battery_polls++;
        }
    }

    if (sender && g_board_periodic.running) {
        (void)sender->setTimeoutUS(DAGU_BOARD_TICK_US);
    }
}

static void
dagu_board_periodic_stop(void)
{
    g_board_periodic.running = 0;
    if (g_board_periodic.timer) {
        g_board_periodic.timer->cancelTimeout();
        if (g_board_periodic.work_loop) {
            (void)g_board_periodic.work_loop->removeEventSource(g_board_periodic.timer);
        }
        g_board_periodic.timer->release();
        g_board_periodic.timer = nullptr;
    }
    if (g_board_periodic.work_loop) {
        g_board_periodic.work_loop->release();
        g_board_periodic.work_loop = nullptr;
    }
}

static int
dagu_board_periodic_start(int en_gpu, int en_cpu, int en_kbd, int en_audio, int en_power)
{
    dagu_board_periodic_stop();
    memset(&g_board_periodic, 0, sizeof(g_board_periodic));
    if (!en_gpu && !en_cpu && !en_kbd && !en_audio && !en_power) return 0;

    g_board_periodic.en_gpu   = en_gpu   ? 1 : 0;
    g_board_periodic.en_cpu   = en_cpu   ? 1 : 0;
    g_board_periodic.en_kbd   = en_kbd   ? 1 : 0;
    g_board_periodic.en_audio = en_audio ? 1 : 0;
    g_board_periodic.en_power = en_power ? 1 : 0;

    g_board_periodic.work_loop = IOWorkLoop::workLoop();
    if (!g_board_periodic.work_loop) return -1;
    OSObject *owner = IOService::getResourceService();
    if (!owner) owner = g_board_periodic.work_loop;
    g_board_periodic.timer = IOTimerEventSource::timerEventSource(owner, &dagu_board_on_periodic_tick);
    if (!g_board_periodic.timer) {
        g_board_periodic.work_loop->release();
        g_board_periodic.work_loop = nullptr;
        return -2;
    }
    if (g_board_periodic.work_loop->addEventSource(g_board_periodic.timer) != kIOReturnSuccess) {
        g_board_periodic.timer->release();
        g_board_periodic.work_loop->release();
        g_board_periodic.timer = nullptr;
        g_board_periodic.work_loop = nullptr;
        return -3;
    }
    g_board_periodic.last_gpu_busy_cycles = dagu_gpu_read_busy_cycles(dagu_board_get_mmio_ops());
    g_board_periodic.running = 1;
    (void)g_board_periodic.timer->setTimeoutUS(DAGU_BOARD_TICK_US);
    return 0;
}

void
dagu_board_drivers_stop(void)
{
    dagu_board_periodic_stop();
    dagu_touch_hid_stop();
}

int      dagu_board_periodic_running(void)     { return g_board_periodic.running; }
uint32_t dagu_board_periodic_ticks(void)       { return g_board_periodic.ticks; }
uint32_t dagu_board_periodic_hall_polls(void)  { return g_board_periodic.hall_polls; }
uint32_t dagu_board_periodic_audio_polls(void) { return g_board_periodic.audio_fault_polls; }
uint32_t dagu_board_periodic_batt_polls(void)  { return g_board_periodic.battery_polls; }
uint32_t dagu_board_periodic_dvfs_ticks(void)  { return g_board_periodic.dvfs_ticks; }

void
dagu_board_fire_periodic_for_test(uint32_t count)
{
#if defined(HOST_XNU_IOKIT_IOTIMEREVENTSOURCE_H)
    for (uint32_t i = 0; i < count && g_board_periodic.timer && g_board_periodic.running; i++) {
        g_board_periodic.timer->fireForTest();
    }
#else
    (void)count;
#endif
}

void
dagu_board_set_now_us(uint64_t now_us)
{
    g_test_now_us = now_us;
    g_test_now_override = 1;
}

uint64_t
dagu_board_now_us(void)
{
    if (g_test_now_override) return g_test_now_us;
#if DAGU_HAS_KERN_CLOCK
    uint64_t abs_t = 0ULL, ns = 0ULL;
    clock_get_uptime(&abs_t);
    absolutetime_to_nanoseconds(abs_t, &ns);
    return ns / 1000ULL;
#else
    g_test_now_us += 1000ULL;
    return g_test_now_us;
#endif
}

/* ---- XNU Non-Cacheable MMIO Window Table (SM8250 complete dagu peripheral map) ---- */
struct DaguMmioWindow {
    uint64_t            phys;
    uint64_t            size;
    IOMemoryDescriptor *desc;
    IOMemoryMap        *map;
    volatile uint8_t   *virt;
};

static DaguMmioWindow g_mmio_windows[] = {
    { DAGU_GCC_BASE,             DAGU_GCC_SIZE,             nullptr, nullptr, nullptr },
    { DAGU_CMD_DB_BASE,          DAGU_CMD_DB_SIZE,          nullptr, nullptr, nullptr },
    { DAGU_GPU_KGSL_BASE,        DAGU_GPU_KGSL_SIZE,        nullptr, nullptr, nullptr },
    { DAGU_GPU_GMU_BASE,         DAGU_GPU_GMU_SIZE,         nullptr, nullptr, nullptr },
    { DAGU_GPU_CC_BASE,          DAGU_GPU_CC_SIZE,          nullptr, nullptr, nullptr },
    { DAGU_GPU_SMMU_BASE,        DAGU_GPU_SMMU_SIZE,        nullptr, nullptr, nullptr },
    { DAGU_GPU_RSCC_BASE,        DAGU_GPU_RSCC_SIZE,        nullptr, nullptr, nullptr },
    { DAGU_GPU_PDC_BASE,         DAGU_GPU_PDC_SIZE,         nullptr, nullptr, nullptr },
    { DAGU_LLCC_BCAST_BASE,      DAGU_LLCC_BCAST_SIZE,      nullptr, nullptr, nullptr },
    { DAGU_EPSS_SILVER_BASE,     DAGU_EPSS_DOMAIN_SIZE,     nullptr, nullptr, nullptr },
    { DAGU_EPSS_GOLD_BASE,       DAGU_EPSS_DOMAIN_SIZE,     nullptr, nullptr, nullptr },
    { DAGU_EPSS_PRIME_BASE,      DAGU_EPSS_DOMAIN_SIZE,     nullptr, nullptr, nullptr },
    { DAGU_TSENS0_TM_BASE,       DAGU_TSENS_TM_SIZE,        nullptr, nullptr, nullptr },
    { DAGU_TSENS1_TM_BASE,       DAGU_TSENS_TM_SIZE,        nullptr, nullptr, nullptr },
    { DAGU_TLMM_WEST_BASE,       SM8250_TLMM_TILE_SIZE,     nullptr, nullptr, nullptr },
    { DAGU_TLMM_SOUTH_BASE,      SM8250_TLMM_TILE_SIZE,     nullptr, nullptr, nullptr },
    { DAGU_TLMM_NORTH_BASE,      SM8250_TLMM_TILE_SIZE,     nullptr, nullptr, nullptr },
    { DAGU_TOUCH_SPI_BASE,       DAGU_TOUCH_SPI_SIZE,       nullptr, nullptr, nullptr },
    { DAGU_BT_UART_BASE,         DAGU_BT_UART_SIZE,         nullptr, nullptr, nullptr },
    { DAGU_KBD_I2C_BASE,         0x00004000ULL,             nullptr, nullptr, nullptr },
    { DAGU_BL_A_I2C_BASE,        0x00004000ULL,             nullptr, nullptr, nullptr },
    { DAGU_BL_B_I2C_BASE,        0x00004000ULL,             nullptr, nullptr, nullptr },
    { DAGU_AUDIO_SE3_I2C_BASE,   0x00004000ULL,             nullptr, nullptr, nullptr },
    { DAGU_AUDIO_SE1_I2C_BASE,   0x00004000ULL,             nullptr, nullptr, nullptr },
    { DAGU_FG_MASTER_I2C_BASE,   0x00004000ULL,             nullptr, nullptr, nullptr },
    { DAGU_FG_SLAVE_I2C_BASE,    0x00004000ULL,             nullptr, nullptr, nullptr },
    { DAGU_USBC_PS5169_I2C_BASE, 0x00004000ULL,             nullptr, nullptr, nullptr },
    { DAGU_USB0_DWC3_BASE,       DAGU_USB0_DWC3_SIZE,       nullptr, nullptr, nullptr },
    { DAGU_USB0_QMP_PHY_BASE,    0x00004000ULL,             nullptr, nullptr, nullptr },
    { DAGU_WIFI_PCIE0_BASE,      DAGU_WIFI_PCIE0_PARF_SIZE, nullptr, nullptr, nullptr },
    { DAGU_WIFI_PCIE0_MHI_BASE,  0x00001000ULL,             nullptr, nullptr, nullptr },
    { DAGU_WIFI_PCIE0_DBI_BASE,  0x00003000ULL,             nullptr, nullptr, nullptr },
    { DAGU_WIFI_PCIE0_CFG_BASE,  0x00004000ULL,             nullptr, nullptr, nullptr },
    { DAGU_WIFI_PCIE0_BAR_BASE,  0x00004000ULL,             nullptr, nullptr, nullptr },
};

volatile uint8_t *
dagu_board_map_mmio_window(uint64_t phys_addr)
{
    constexpr size_t kCount = sizeof(g_mmio_windows) / sizeof(g_mmio_windows[0]);
    for (size_t i = 0; i < kCount; ++i) {
        DaguMmioWindow &w = g_mmio_windows[i];
        if (phys_addr < w.phys || phys_addr + 4ULL > w.phys + w.size) continue;
        volatile uint8_t *virt = __atomic_load_n(&w.virt, __ATOMIC_ACQUIRE);
        if (!virt) {
            /* Never hold a spinlock across blocking IOKit allocations/mappings:
             * allocate outside any lock and publish atomically with CAS. */
            IOMemoryDescriptor *desc = IOMemoryDescriptor::withPhysicalAddress(
                static_cast<IOPhysicalAddress>(w.phys),
                static_cast<IOByteCount>(w.size),
                kIODirectionInOut
            );
            if (!desc) return nullptr;
            IOMemoryMap *map = desc->map(kIOMapInhibitCache);
            if (!map) {
                desc->release();
                return nullptr;
            }
            volatile uint8_t *cand = reinterpret_cast<volatile uint8_t *>(map->getVirtualAddress());
            volatile uint8_t *expected = nullptr;
            if (__atomic_compare_exchange_n(&w.virt, &expected, cand, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
                w.desc = desc;
                w.map  = map;
                virt = cand;
            } else {
                map->release();
                desc->release();
                virt = expected;
            }
            if (!virt) return nullptr;
        }
        return virt + (phys_addr - w.phys);
    }
    return nullptr;
}

static volatile uint32_t *
dagu_xnu_resolve_reg32(uint64_t phys_addr)
{
    return reinterpret_cast<volatile uint32_t *>(dagu_board_map_mmio_window(phys_addr));
}

static uint32_t
dagu_xnu_mmio_read32(void *ctx, uint64_t phys_addr)
{
    (void)ctx;
    volatile uint32_t *reg = dagu_xnu_resolve_reg32(phys_addr);
    return reg ? *reg : 0xFFFFFFFFU;
}

static void
dagu_xnu_mmio_write32(void *ctx, uint64_t phys_addr, uint32_t val)
{
    (void)ctx;
    volatile uint32_t *reg = dagu_xnu_resolve_reg32(phys_addr);
    if (reg) {
        *reg = val;
#if defined(__aarch64__)
        __asm__ volatile("dsb sy" ::: "memory");
#endif
    }
}

static void
dagu_xnu_delay_us(void *ctx, uint32_t us)
{
    (void)ctx;
    IODelay(us);
}

static const dagu_mmio_ops_t g_xnu_mmio_ops = {
    nullptr, dagu_xnu_mmio_read32, dagu_xnu_mmio_write32, dagu_xnu_delay_us,
};

const dagu_mmio_ops_t *
dagu_board_get_mmio_ops(void)
{
    return g_override_mmio ? g_override_mmio : &g_xnu_mmio_ops;
}

void
dagu_board_drivers_set_mmio_ops(const dagu_mmio_ops_t *ops)
{
    g_override_mmio = ops;
}

void
dagu_board_set_panel_sink(void (*sink)(const char *line))
{
    g_panel_sink = sink;
}

uint32_t
dagu_board_panel_lines_emitted(void)
{
    return g_panel_lines_emitted;
}

static dagu_gpu_fw_bundle_t g_userland_gpu_fw = {};
static uint32_t             g_userland_fw_mask = 0U; /* bit0=gmu, bit1=sqe, bit2=zap, bit3=bt */

void
dagu_board_set_cpu_load_sampler(dagu_cpu_tick_sampler_fn fn, void *ctx)
{
    g_cpu_tick_sampler = fn;
    g_cpu_sampler_ctx = ctx;
    dagu_cpu_load_tracker_init(&g_cpu_load_tracker);
}

void
dagu_board_drivers_reset_for_test(void)
{
    dagu_board_periodic_stop();
    g_dagu_drivers_probed = 0U;
    g_dagu_live_gpu = 0;
    g_dagu_live_bt = 0;
    g_dagu_perf_mode = 0;
    g_cpu_tick_sampler = nullptr;
    g_cpu_sampler_ctx = nullptr;
    dagu_cpu_load_tracker_init(&g_cpu_load_tracker);
    g_panel_lines_emitted = 0U;
    memset(&g_userland_gpu_fw, 0, sizeof(g_userland_gpu_fw));
    g_userland_fw_mask = 0U;
}

/* Kernel-side ingestion endpoint for userspace dagu-firmware-loader (IORegistryEntrySetCFProperty).
 * Returns 0 on accepted blob, <0 on invalid name/payload. Triggers deferred live GPU/BT bring-up
 * when firmware arrives after bsd_init(). */
int
dagu_board_ingest_firmware_blob(const char *name, const uint8_t *data, size_t len)
{
    if (!name || !data || len == 0U) return -1;
    if (strcmp(name, "dagu-bt-firmware.bin") == 0) {
        int rc = dagu_bt_register_bundle(data, len);
        if (rc == 0) {
            g_userland_fw_mask |= (1U << 3);
            if (g_dagu_live_bt) {
                (void)dagu_bt_service_start(1, nullptr, 0U, nullptr, 0U, dagu_bt_row, sizeof(dagu_bt_row));
            }
        }
        return rc;
    }
    if (strcmp(name, "a650_gmu.bin") == 0) {
        if (len < DAGU_A650_GMU_MIN_BYTES || len > DAGU_A650_GMU_MAX_BYTES) return -2;
        g_userland_gpu_fw.gmu_fw = data;
        g_userland_gpu_fw.gmu_bytes = len;
        g_userland_fw_mask |= (1U << 0);
    } else if (strcmp(name, "a650_sqe.fw") == 0) {
        if (len < DAGU_A650_SQE_MIN_BYTES || len > DAGU_A650_SQE_MAX_BYTES) return -3;
        g_userland_gpu_fw.sqe_fw = data;
        g_userland_gpu_fw.sqe_bytes = len;
        g_userland_fw_mask |= (1U << 1);
    } else if (strcmp(name, "a650_zap.mdt") == 0) {
        if (len < DAGU_A650_ZAP_MIN_BYTES || data[0] != 0x7FU || data[1] != 'E' || data[2] != 'L' || data[3] != 'F') return -4;
        g_userland_gpu_fw.zap_mdt = data;
        g_userland_gpu_fw.zap_bytes = len;
        g_userland_fw_mask |= (1U << 2);
    } else {
        return -5;
    }
    /* Once both a650_gmu.bin and a650_sqe.fw have been delivered, validate, publish, and trigger live bring-up */
    if ((g_userland_fw_mask & 0x3U) == 0x3U) {
        uint32_t sqe_ver = 0U;
        if (dagu_gpu_validate_firmware(&g_userland_gpu_fw, &sqe_ver) != 0) return -6;
        dagu_gpu_register_firmware(&g_userland_gpu_fw);
        if (g_dagu_live_gpu) {
            (void)dagu_gpu_probe_run(1, 4U, dagu_gpu_row, sizeof(dagu_gpu_row));
        }
    }
    return 0;
}

uint32_t
dagu_board_ingested_fw_mask(void)
{
    return g_userland_fw_mask;
}

/* Snapshot of live board telemetry exposed to macOS userspace (dagu-thermald / diagnostics) */
typedef struct dagu_board_telemetry {
    int32_t  die_temp_mc;
    uint32_t thermal_pressure_level;
    uint32_t gpu_mhz;
    uint32_t gx_collapsed;
    int32_t  backlight_pct;
    uint32_t lid_closed;
    uint32_t battery_soc_pct;
    uint32_t fw_ingested_mask;
} dagu_board_telemetry_t;

void
dagu_board_export_telemetry(dagu_board_telemetry_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->die_temp_mc            = dagu_sched_read_die_temp_mc();
    out->thermal_pressure_level = dagu_sched_thermal_pressure_level();
    out->gpu_mhz                = dagu_gpu_dvfs_current_mhz();
    out->gx_collapsed           = static_cast<uint32_t>(dagu_gpu_dvfs_is_gx_collapsed());
    out->backlight_pct          = dagu_backlight_current_percent();
    out->lid_closed             = static_cast<uint32_t>(dagu_backlight_is_lid_closed());
    const dagu_battery_pack_t *bp = dagu_power_get_snapshot();
    out->battery_soc_pct        = bp ? bp->soc_pct : 0U;
    out->fw_ingested_mask       = g_userland_fw_mask;
}

static int
dagu_boot_arg_int(const char *name, int default_val)
{
    int v = default_val;
    if (PE_parse_boot_argn(name, &v, sizeof(v))) return v;
    return default_val;
}

#if DAGU_HAS_REAL_IOREGISTRY
} /* extern "C" */

/* IORegistry service bridging privileged macOS LaunchDaemons (dagu-firmware-loader & dagu-thermald)
 * to kernel drivers. Uses proper OSMetaClass / OSTypeAlloc / free() lifecycle and enforces root
 * administrator privilege before accepting firmware or scheduler policy mutations. */
class DaguBoardRegistryService : public IOService {
    OSDeclareDefaultStructors(DaguBoardRegistryService);
    OSDictionary *retained_fw_[4] = { nullptr, nullptr, nullptr, nullptr };
    uint32_t      retained_fw_count_ = 0U;
public:
    virtual void free(void) override {
        for (uint32_t i = 0; i < retained_fw_count_ && i < 4U; i++) {
            if (retained_fw_[i]) {
                retained_fw_[i]->release();
                retained_fw_[i] = nullptr;
            }
        }
        retained_fw_count_ = 0U;
        IOService::free();
    }
    virtual IOReturn setProperties(OSObject *properties) override {
        if (IOUserClient::clientHasPrivilege(current_task(), kIOClientPrivilegeAdministrator) != kIOReturnSuccess) {
            return kIOReturnNotPrivileged;
        }
        OSDictionary *dict = OSDynamicCast(OSDictionary, properties);
        if (!dict) return kIOReturnBadArgument;

        if (OSNumber *lpm = OSDynamicCast(OSNumber, dict->getObject("DaguLowPowerMode"))) {
            dagu_sched_set_low_power_mode(lpm->unsigned32BitValue() ? 1 : 0);
        }
        if (OSNumber *bg = OSDynamicCast(OSNumber, dict->getObject("DaguBackgroundOnly"))) {
            dagu_sched_set_background_only(bg->unsigned32BitValue() ? 1 : 0);
        }
        if (OSDictionary *fw = OSDynamicCast(OSDictionary, dict->getObject("DaguFirmwareBundle"))) {
            if (retained_fw_count_ >= 4U) return kIOReturnExclusiveAccess;
            fw->retain();
            const char *const kNames[4] = {
                "a650_gmu.bin", "a650_sqe.fw", "a650_zap.mdt", "dagu-bt-firmware.bin"
            };
            int accepted = 0;
            for (int i = 0; i < 4; i++) {
                OSData *blob = OSDynamicCast(OSData, fw->getObject(kNames[i]));
                if (!blob || !blob->getLength()) continue;
                const uint8_t *bytes = static_cast<const uint8_t *>(blob->getBytesNoCopy());
                if (bytes && dagu_board_ingest_firmware_blob(kNames[i], bytes, blob->getLength()) == 0) {
                    accepted++;
                }
            }
            if (accepted > 0) {
                retained_fw_[retained_fw_count_++] = fw;
            } else {
                fw->release();
                return kIOReturnBadArgument;
            }
        }
        return kIOReturnSuccess;
    }
};
OSDefineMetaClassAndStructors(DaguBoardRegistryService, IOService);
static DaguBoardRegistryService *g_dagu_reg_svc = nullptr;
static int32_t                   g_dagu_reg_last_temp_mc = 0;
static uint32_t                  g_dagu_reg_last_pressure = 0xFFFFFFFFU;

extern "C" {
#endif

static void
dagu_board_sync_ioregistry_telemetry(void)
{
#if DAGU_HAS_REAL_IOREGISTRY
    if (!g_dagu_reg_svc) return;
    int32_t temp_mc = dagu_sched_read_die_temp_mc();
    uint32_t pressure = dagu_sched_thermal_pressure_level();
    if (temp_mc != g_dagu_reg_last_temp_mc || pressure != g_dagu_reg_last_pressure) {
        g_dagu_reg_last_temp_mc = temp_mc;
        g_dagu_reg_last_pressure = pressure;
        /* Sign-extend temp_mc to 64-bit OSNumber so negative temperatures serialize cleanly to CFNumber */
        g_dagu_reg_svc->setProperty("DaguDieTempMilliC", static_cast<uint64_t>(static_cast<int64_t>(temp_mc)), 64U);
        g_dagu_reg_svc->setProperty("DaguThermalPressureLevel", static_cast<uint64_t>(pressure), 32U);
        g_dagu_reg_svc->messageClients(kIOMessageServicePropertyChange);
    }
#endif
}

static void
dagu_board_register_ioregistry_service(void)
{
#if DAGU_HAS_REAL_IOREGISTRY
    if (g_dagu_reg_svc) return;
    IOService *root = IOService::getResourceService();
    if (!root) return;
    DaguBoardRegistryService *svc = OSTypeAlloc(DaguBoardRegistryService);
    if (!svc) return;
    if (!svc->init()) {
        svc->release();
        return;
    }
    svc->setName("DaguBoardDrivers");
    if (!svc->attach(root)) {
        svc->release();
        return;
    }
    g_dagu_reg_svc = svc;
    dagu_board_sync_ioregistry_telemetry();
    svc->registerService();
    svc->release(); /* root retains svc after attach() */
#endif
}

static void
dagu_emit_diag_row(int diag, int panel_diag, const char *row)
{
    if (!row) return;
    if (diag) IOLog("DaguDrivers: %s\n", row);
    if (panel_diag) {
        g_panel_lines_emitted++;
        if (g_panel_sink) {
            g_panel_sink(row);
        } else if (&boot_progress_stage != nullptr) {
            boot_progress_stage(row);
        }
    }
}

void
dagu_board_drivers_probe(void)
{
    if (!OSCompareAndSwap(0, 1, &g_dagu_drivers_probed)) return;

    int diag       = dagu_boot_arg_int("dagu-diag", 1);
    int panel_diag = dagu_boot_arg_int("dagu-panel-diag", 1);
    int live       = dagu_boot_arg_int("dagu-hw-live", 0);
    int rot_deg    = dagu_boot_arg_int("dagu-touch-rot", 0);
    int disp_hz    = dagu_boot_arg_int("dagu-display-hz", DAGU_PANEL_REFRESH_HZ);
    int dvfs_en    = dagu_boot_arg_int("dagu-dvfs", 1);
    int bl_pct     = dagu_boot_arg_int("dagu-bl-pct", 65);
    g_dagu_perf_mode = dagu_boot_arg_int("dagu-perf", 1);
    int gpu_fast   = dagu_boot_arg_int("dagu-gpu-fast", 1);
    int gpu_diag   = dagu_boot_arg_int("dagu-gpu-diag", 0);
    if (&native_adreno_diag_enabled != nullptr) {
        native_adreno_diag_enabled = (gpu_diag || !gpu_fast) ? 1U : 0U;
    }

    /* Per-module live isolation overrides (default to global dagu-hw-live) */
    int live_gpu   = dagu_boot_arg_int("dagu-live-gpu",   live);
    int live_cpu   = dagu_boot_arg_int("dagu-live-cpu",   live);
    int live_touch = dagu_boot_arg_int("dagu-live-touch", live);
    int live_bl    = dagu_boot_arg_int("dagu-live-bl",    live);
    int live_kbd   = dagu_boot_arg_int("dagu-live-kbd",   live);
    int live_wifi  = dagu_boot_arg_int("dagu-live-wifi",  live);
    int live_bt    = dagu_boot_arg_int("dagu-live-bt",    live);
    int live_audio = dagu_boot_arg_int("dagu-live-audio", live);
    int live_usbc  = dagu_boot_arg_int("dagu-live-usbc",  live);
    int live_power = dagu_boot_arg_int("dagu-live-power", live);

    g_dagu_live_gpu = (dagu_boot_arg_int("dagu-gpu", 1) && live_gpu) ? 1 : 0;
    g_dagu_live_bt  = (dagu_boot_arg_int("dagu-bt", 1) && live_bt) ? 1 : 0;

    IOLog("DaguDrivers: Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC) macOS 27.3 hub start (live=%d)\n", live);

    dagu_sched_init_all();
    dagu_sched_set_hw_live(live_gpu, live_cpu);
    dagu_orientation_init_degrees(rot_deg);
    snprintf(
        dagu_sched_row, sizeof(dagu_sched_row),
        "sched=dynamic panel=%ux%u@%dHz(budget=%uus) cpu=4xA55+3xA77+1xPrime gpu_dvfs=%d(305-670MHz)",
        DAGU_PANEL_WIDTH, DAGU_PANEL_HEIGHT, disp_hz,
        disp_hz > 0 ? (1000000U / static_cast<uint32_t>(disp_hz)) : 8333U, dvfs_en
    );
    dagu_emit_diag_row(diag, panel_diag, dagu_sched_row);

    /* 0. SM8250 QUPv3 Wrap0/Wrap1/Wrap2 clock keep-alive */
    int any_qup_live = live || live_touch || live_bl || live_kbd || live_bt || live_audio || live_usbc || live_power;
    if (any_qup_live) {
        dagu_clk_audit_t audit = {};
        int clk_rc = dagu_clk_keepalive_qupv3_all(dagu_board_get_mmio_ops(), &audit);
        snprintf(dagu_clk_row, sizeof(dagu_clk_row),
                 "clk=qupv3 live=1 rc=%d wrap0=%u wrap1=%u wrap2=%u", clk_rc,
                 static_cast<unsigned>(audit.wrap0_online),
                 static_cast<unsigned>(audit.wrap1_online),
                 static_cast<unsigned>(audit.wrap2_online));
    } else {
        snprintf(dagu_clk_row, sizeof(dagu_clk_row),
                 "clk=qupv3 live=0 gcc=0x%llx vote1=0x%x vote2=0x%x",
                 (unsigned long long)DAGU_GCC_BASE, GCC_APCS_VOTE_1, GCC_APCS_VOTE_2);
    }
    dagu_emit_diag_row(diag, panel_diag, dagu_clk_row);

    /* 1. Adreno 650 GPU / Metal (starts balanced at level 4 = 490 MHz, scales dynamically 305..670 MHz) */
    if (dagu_boot_arg_int("dagu-gpu", 1)) {
        (void)dagu_gpu_probe_run(live_gpu, 4U, dagu_gpu_row, sizeof(dagu_gpu_row));
    } else {
        snprintf(dagu_gpu_row, sizeof(dagu_gpu_row), "gpu=disabled(boot-arg)");
    }
    dagu_emit_diag_row(diag, panel_diag, dagu_gpu_row);

    /* 2. Himax HX83121 Touch -> IOHIDDevice + IOWorkLoop */
    if (dagu_boot_arg_int("dagu-touch", 1)) {
        (void)dagu_touch_hid_start(live_touch, rot_deg, dagu_touch_row, sizeof(dagu_touch_row));
    } else {
        snprintf(dagu_touch_row, sizeof(dagu_touch_row), "touch=disabled(boot-arg)");
    }
    dagu_emit_diag_row(diag, panel_diag, dagu_touch_row);

    /* 3. Runtime Dual KTZ8866 Backlight + Orientation Manager */
    if (dagu_boot_arg_int("dagu-backlight", 1)) {
        (void)dagu_backlight_service_start(live_bl, bl_pct, dagu_backlight_row, sizeof(dagu_backlight_row));
    } else {
        snprintf(dagu_backlight_row, sizeof(dagu_backlight_row), "backlight=disabled(boot-arg)");
    }
    dagu_emit_diag_row(diag, panel_diag, dagu_backlight_row);

    /* 4. Nanosic 803 Magnetic Keyboard Dock + Dual Hall Lid Sensor */
    if (dagu_boot_arg_int("dagu-kbd", 1)) {
        (void)dagu_kbd_service_start(live_kbd, dagu_kbd_row, sizeof(dagu_kbd_row));
    } else {
        snprintf(dagu_kbd_row, sizeof(dagu_kbd_row), "kbd=disabled(boot-arg)");
    }
    dagu_emit_diag_row(diag, panel_diag, dagu_kbd_row);

    /* 5. QCA6390 Wi-Fi 6 & Bluetooth 5.2 (auto-loads registered DAGUBTFW bundle) */
    if (dagu_boot_arg_int("dagu-wifi", 1)) {
        (void)dagu_wifi_service_start(live_wifi, 0ULL, 0U, dagu_wifi_row, sizeof(dagu_wifi_row));
    } else {
        snprintf(dagu_wifi_row, sizeof(dagu_wifi_row), "wifi=disabled(boot-arg)");
    }
    dagu_emit_diag_row(diag, panel_diag, dagu_wifi_row);

    if (dagu_boot_arg_int("dagu-bt", 1)) {
        (void)dagu_bt_service_start(live_bt, nullptr, 0U, nullptr, 0U, dagu_bt_row, sizeof(dagu_bt_row));
    } else {
        snprintf(dagu_bt_row, sizeof(dagu_bt_row), "bt=disabled(boot-arg)");
    }
    dagu_emit_diag_row(diag, panel_diag, dagu_bt_row);

    /* 6. Quad CS35L41 Audio + LPASS TDM PCM */
    if (dagu_boot_arg_int("dagu-audio", 1)) {
        (void)dagu_audio_service_start(live_audio, rot_deg, dagu_audio_row, sizeof(dagu_audio_row));
    } else {
        snprintf(dagu_audio_row, sizeof(dagu_audio_row), "audio=disabled(boot-arg)");
    }
    dagu_emit_diag_row(diag, panel_diag, dagu_audio_row);

    /* 7. USB-C Host (Synopsys DWC3 xHCI + Parade PS5169 Redriver) */
    if (dagu_boot_arg_int("dagu-usbc", 1)) {
        (void)dagu_usbc_service_start(live_usbc, dagu_usbc_row, sizeof(dagu_usbc_row));
    } else {
        snprintf(dagu_usbc_row, sizeof(dagu_usbc_row), "usbc=disabled(boot-arg)");
    }
    dagu_emit_diag_row(diag, panel_diag, dagu_usbc_row);

    /* 8. Dual TI BQ27Z561 Battery Fuel Gauge (10,000 mAh Pack -> IOPMPowerSource) */
    if (dagu_boot_arg_int("dagu-power", 1)) {
        (void)dagu_power_service_start(live_power, dagu_power_row, sizeof(dagu_power_row));
    } else {
        snprintf(dagu_power_row, sizeof(dagu_power_row), "power=disabled(boot-arg)");
    }
    dagu_emit_diag_row(diag, panel_diag, dagu_power_row);

    /* 9. Publish IORegistry service ("DaguBoardDrivers") for macOS LaunchDaemons */
    dagu_board_register_ioregistry_service();

    /* 10. Start unified board periodic runtime scheduler (kbd, Hall lid, DVFS/TSENS, audio faults, battery) */
    (void)dagu_board_periodic_start(
        dvfs_en && live_gpu,
        dvfs_en && live_cpu,
        dagu_boot_arg_int("dagu-kbd", 1) && live_kbd,
        dagu_boot_arg_int("dagu-audio", 1) && live_audio,
        dagu_boot_arg_int("dagu-power", 1) && live_power
    );
}

} /* extern "C" */

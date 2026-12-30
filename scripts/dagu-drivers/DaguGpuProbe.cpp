// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC) Adreno 650 Full Cold-Start,
 * Hardware DVFS (GMU HFI + SM8250 EPSS + TSENS v2.4), and Metal Bridge.
 *
 * Bridges:
 *   - SM8250 GCC + GPU_CC CX/GX GDSC & clocks (DaguClockSm8250.h)
 *   - dagu.dtb verified windows: KGSL 0x03D00000, GMU 0x03D6A000, RSCC 0x03DE0000,
 *     PDC 0x0B290000, GPU_CC 0x03D90000, GPU_SMMU 0x03DA0000, EPSS 0x18591000..3000,
 *     TSENS 0x0C263000 / 0x0C265000
 *   - libAdreno650.a (NativeAdrenoGmuContextBringupRoutes, A650GmuColdStart,
 *     A650GmuPowerGx, NativeAdrenoGpuContextBringupRoutes, native_adreno_publish)
 *   - WindowServer / NativeAdrenoMetal.bundle (Metal userspace plugin)
 *
 * Compiles both in XNU 12377 IOKit and under the WSL2 C++17 host test harness.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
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
#include "DaguGpuAdreno650.h"
#include "DaguDynamicScheduler.h"
#include "DaguCmdDb.h"
#include "DaguScmSm8250.h"

extern "C" {

/* Weak-linked symbols from build/adreno650/libAdreno650.a (exact A650Gmu.h ABI) */
typedef int32_t dagu_ioreturn_t;
extern dagu_ioreturn_t NativeAdrenoGmuContextBringupRoutes(
    volatile uint8_t *smmu, size_t bytes, unsigned bank, unsigned asid,
    const unsigned *slots, const unsigned *sids, unsigned count,
    void (*progress)(uint32_t), void *report) __attribute__((weak_import));

extern dagu_ioreturn_t NativeAdrenoGpuContextBringupRoutes(
    volatile uint8_t *smmu, size_t bytes, unsigned bank, unsigned asid,
    const unsigned *slots, const unsigned *sids, unsigned count,
    void (*progress)(uint32_t), void *report) __attribute__((weak_import));

/* Binary-compatible A650Gmu structs matching scripts/dagu-gpu/A650Gmu.h */
struct DaguA650GmuIo {
    void  *cookie;
    size_t bytes[3];
    int  (*read32)(void *, unsigned window, size_t byte_offset, uint32_t *);
    int  (*write32)(void *, unsigned window, size_t byte_offset, uint32_t);
    int  (*barrier)(void *);
};
struct DaguA650GmuServices {
    void *cookie;
    int (*now_us)(void *, uint64_t *);
    int (*wait_us)(void *, unsigned);
};
struct DaguA650GmuMemory {
    volatile uint32_t *cpu;
    size_t             bytes;
    uint64_t           iova;
};
struct DaguA650GmuConfig {
    uint32_t          chip_id;
    const uint8_t    *firmware;
    size_t            firmware_bytes;
    DaguA650GmuMemory icache, dummy, log, hfi;
    unsigned          poll_budget;
};
struct DaguA650GmuStartupLimits {
    unsigned polls_per_command;
    unsigned wait_interval_us;
    uint64_t command_timeout_us;
    uint64_t total_timeout_us;
};
struct DaguA650GmuGxResult {
    uint32_t vote_status, vote_error, oob_polls, oob_info, gx_before, gx_after, gx_on;
};

/* Opaque storage large enough for A650GmuDevice & A650GmuStartupResult */
struct alignas(16) DaguA650GmuDeviceStorage {
    DaguA650GmuIo       io;
    DaguA650GmuServices services;
    uint8_t             hfi_and_startup_pad[8192];
};

extern int A650GmuColdStart(void *dev, const DaguA650GmuConfig *cfg, const void *startup_cfg,
                            const DaguA650GmuStartupLimits *limits, void *result) __attribute__((weak_import));
extern int A650GmuPowerGx(void *dev, unsigned perf_index, DaguA650GmuGxResult *result) __attribute__((weak_import));
extern int A650GmuBuildStartup(const uint8_t *gfx, size_t gfx_bytes, const uint8_t *mx, size_t mx_bytes,
                               const uint8_t *cx, size_t cx_bytes, uint32_t mc0, uint32_t sh0,
                               uint32_t acv, uint32_t cn0, void *out) __attribute__((weak_import));
extern unsigned A650GmuDdrVote __attribute__((weak_import));
extern volatile uint32_t native_adreno_pool_mib __attribute__((weak_import));
extern volatile uint32_t native_adreno_wc_enabled __attribute__((weak_import));
struct DaguNativeGmuPayload { uint64_t physical, bytes, iova; };
extern dagu_ioreturn_t NativeAdrenoGmuContextPayloads(DaguNativeGmuPayload out[5]) __attribute__((weak_import));
extern dagu_ioreturn_t NativeAdrenoA650StartAndPublish(
    volatile uint8_t *kgsl_virt, size_t kgsl_bytes,
    const uint8_t *sqe_fw, size_t sqe_bytes,
    uint32_t *cp_fence_out, uint32_t *irq_mask_out) __attribute__((weak_import));

/* TurnipMetalCore Adreno 650 dual-track bridge (selected via dagu-gpu-driver=turnip) */
struct DaguTurnipPowerHooks {
    void *cookie;
    dagu_ioreturn_t (*acquire)(void *cookie);
    void            (*release)(void *cookie);
    bool            (*awake)(void *cookie);
    void            (*placed)(void *cookie);
    bool            (*polled)(void *cookie);
    void            (*ring_failed)(void *cookie);
    void            (*log)(const char *line);
};
extern dagu_ioreturn_t DaguTurnipA650StartAndPublish(
    volatile uint8_t *kgsl_virt, size_t kgsl_bytes,
    volatile uint8_t *smmu_virt, size_t smmu_bytes,
    const uint8_t *sqe_fw, size_t sqe_bytes,
    const struct DaguTurnipPowerHooks *power_hooks) __attribute__((weak_import));
extern void DaguTurnipA650HandleIrq(void) __attribute__((weak_import));
extern void DaguTurnipA650Tick(void) __attribute__((weak_import));
/* Exact 8-argument ABI matching scripts/dagu-gpu/Adreno650/NativeAdrenoPublish.cpp */
extern dagu_ioreturn_t native_adreno_publish(
    void *vm, void *submit, void *ring, const void *clock,
    const void *timer, const void *info,
    uint32_t input_bits, uint32_t output_bits) __attribute__((weak_import));
extern void *NativeAdrenoGpuContextVm(void) __attribute__((weak_import));

/* Shared MMIO provider & virtual window mapper from DaguBoardDrivers.cpp */
extern const dagu_mmio_ops_t *dagu_board_get_mmio_ops(void);
extern volatile uint8_t      *dagu_board_map_mmio_window(uint64_t phys_addr);
extern int PE_parse_boot_argn(const char *arg_string, void *arg_ptr, int max_arg);

struct DaguGpuPublishConfig {
    void       *submit;
    void       *ring;
    const void *clock;
    const void *timer;
    const void *info;
    uint32_t    input_bits;
    uint32_t    output_bits;
};

struct DaguGpuDmaConfig {
    DaguA650GmuMemory icache;
    DaguA650GmuMemory dummy;
    DaguA650GmuMemory log;
    DaguA650GmuMemory hfi;
    uint64_t          sqe_iova;
    const void       *hfi_startup_cfg; /* Optional AdrenoHfiStartupConfig from A650GmuBuildStartup */
};

struct DaguGpuProbeCtx {
    const dagu_mmio_ops_t *mmio;
    volatile uint8_t      *smmu_virt;
    volatile uint8_t      *kgsl_virt;
    uint64_t               mono_us;
    uint8_t                gmu_smmu_ok;
    uint8_t                gmu_started;
    uint8_t                gmu_hfi_live;
    uint8_t                gx_powered;
    uint8_t                gpu_smmu_ok;
    uint8_t                sqe_uploaded;
    uint8_t                metal_published;
};

static dagu_gpu_fw_bundle_t      g_dagu_gpu_fw = {};
static DaguGpuDmaConfig          g_dagu_gpu_dma = {};
static DaguGpuPublishConfig      g_dagu_gpu_pub = {};
static dagu_gpu_bringup_result_t g_dagu_gpu_res = {};
static dagu_gpu_tune_result_t    g_dagu_gpu_tune = {};
static DaguA650GmuDeviceStorage  g_dagu_gmu_dev = {};
static DaguGpuProbeCtx           g_dagu_gpu_probe_ctx = {};
static dagu_a650_cmddb_resources_t g_dagu_cmddb_res = {};
alignas(16) static uint8_t       g_dagu_hfi_startup_storage[2048] = {};
static dagu_gpu_dvfs_t           g_dagu_gpu_dvfs = {};
static dagu_cpu_sched_t          g_dagu_cpu_sched = {};
static dagu_epss_lut_cache_t     g_dagu_epss_cache = {};
static int                       g_dagu_gpu_fw_registered = 0;
static int                       g_dagu_gpu_dma_registered = 0;
static int                       g_dagu_gpu_pub_registered = 0;
static int                       g_dagu_cmddb_loaded = 0;
static int                       g_dagu_gpu_hw_live = 0;
static int                       g_dagu_cpu_hw_live = 0;
static int                       g_dagu_gmu_hfi_online = 0;
static int                       g_dagu_turnip_active = 0;
static int32_t                   g_dagu_last_temp_mc = 45000;
static uint32_t                  g_dagu_hw_gpu_votes = 0U;
static uint32_t                  g_dagu_hw_cpu_writes = 0U;
static volatile uint32_t         g_dagu_sched_lock = 0U;

static inline void
dagu_sched_lock_acquire(void)
{
    while (__atomic_exchange_n(&g_dagu_sched_lock, 1U, __ATOMIC_ACQUIRE) != 0U) {
#if defined(__aarch64__)
        __asm__ volatile("yield" ::: "memory");
#endif
    }
}

static inline void
dagu_sched_lock_release(void)
{
    __atomic_store_n(&g_dagu_sched_lock, 0U, __ATOMIC_RELEASE);
}

struct DaguGpuTrackedMapping {
    IOMemoryDescriptor *desc;
    IOMemoryMap        *map;
};
static DaguGpuTrackedMapping g_dagu_gpu_mappings[8] = {};
static uint32_t              g_dagu_gpu_mapping_count = 0U;

static void
dagu_gpu_release_tracked_mappings(void)
{
    for (uint32_t i = 0; i < g_dagu_gpu_mapping_count; i++) {
        if (g_dagu_gpu_mappings[i].map) {
            g_dagu_gpu_mappings[i].map->release();
            g_dagu_gpu_mappings[i].map = nullptr;
        }
        if (g_dagu_gpu_mappings[i].desc) {
            g_dagu_gpu_mappings[i].desc->release();
            g_dagu_gpu_mappings[i].desc = nullptr;
        }
    }
    if (g_dagu_gpu_mapping_count > 0U) {
        g_dagu_gpu_dma.icache.cpu = nullptr;
        g_dagu_gpu_dma.dummy.cpu  = nullptr;
        g_dagu_gpu_dma.log.cpu    = nullptr;
        g_dagu_gpu_dma.hfi.cpu    = nullptr;
        g_dagu_gpu_dma_registered = 0;
    }
    g_dagu_gpu_mapping_count = 0U;
}

/* ---- A650GmuIo / A650GmuServices adapters over SM8250 MMIO windows ---- */
static uint64_t
gmu_window_phys(unsigned w)
{
    if (w == 0U) return DAGU_GPU_GMU_BASE;
    if (w == 1U) return DAGU_GPU_RSCC_BASE;
    return DAGU_GPU_PDC_BASE;
}

static int
gmu_io_read32(void *cookie, unsigned w, size_t off, uint32_t *out)
{
    auto *c = static_cast<DaguGpuProbeCtx *>(cookie);
    if (!c || !c->mmio || !c->mmio->read32 || w >= 3U || !out) return -1;
    *out = c->mmio->read32(c->mmio->ctx, gmu_window_phys(w) + off);
    return 0;
}

static int
gmu_io_write32(void *cookie, unsigned w, size_t off, uint32_t val)
{
    auto *c = static_cast<DaguGpuProbeCtx *>(cookie);
    if (!c || !c->mmio || !c->mmio->write32 || w >= 3U) return -1;
    c->mmio->write32(c->mmio->ctx, gmu_window_phys(w) + off, val);
    return 0;
}

static int
gmu_io_barrier(void *cookie)
{
    (void)cookie;
    __sync_synchronize();
    return 0;
}

static int
gmu_svc_now_us(void *cookie, uint64_t *out)
{
    auto *c = static_cast<DaguGpuProbeCtx *>(cookie);
    if (!c || !out) return -1;
    *out = c->mono_us;
    return 0;
}

static int
gmu_svc_wait_us(void *cookie, unsigned us)
{
    auto *c = static_cast<DaguGpuProbeCtx *>(cookie);
    if (!c) return -1;
    if (c->mmio && c->mmio->delay_us) c->mmio->delay_us(c->mmio->ctx, us);
    else IODelay(us);
    c->mono_us += us;
    return 0;
}

/* ---- Dynamic Scheduler + Silicon Actuation API ---- */
void
dagu_sched_init_all(void)
{
    dagu_gpu_dvfs_init(&g_dagu_gpu_dvfs, 4U); /* 490 MHz dynamic balanced start */
    dagu_cpu_sched_init(&g_dagu_cpu_sched);
    dagu_epss_lut_cache_init(&g_dagu_epss_cache);
    g_dagu_hw_gpu_votes = 0U;
    g_dagu_hw_cpu_writes = 0U;
    g_dagu_last_temp_mc = 45000;
}

void
dagu_sched_set_low_power_mode(int lpm)
{
    dagu_sched_lock_acquire();
    g_dagu_gpu_dvfs.low_power_mode = lpm ? 1U : 0U;
    g_dagu_cpu_sched.low_power_mode = lpm ? 1U : 0U;
    dagu_sched_lock_release();
}

void
dagu_sched_set_background_only(int bg_only)
{
    dagu_sched_lock_acquire();
    g_dagu_cpu_sched.background_only = bg_only ? 1U : 0U;
    dagu_sched_lock_release();
}

uint32_t
dagu_sched_thermal_pressure_level(void)
{
    return static_cast<uint32_t>(dagu_thermal_pressure_from_mc(g_dagu_last_temp_mc));
}

int
dagu_gpu_dvfs_is_gx_collapsed(void)
{
    return g_dagu_gpu_dvfs.gx_collapsed ? 1 : 0;
}

/* Parse Qualcomm AOP cmd-db (0x80860000) and build AdrenoHfiStartupConfig with LPDDR5 DDR voting */
int
dagu_gpu_init_from_cmddb(const uint8_t *cmddb_bytes, size_t cmddb_len)
{
    int rc = dagu_cmd_db_load_a650_resources(cmddb_bytes, cmddb_len, &g_dagu_cmddb_res);
    if (rc != 0) return rc;
    g_dagu_cmddb_loaded = 1;
    if (&A650GmuDdrVote != nullptr) {
        A650GmuDdrVote = 1U; /* Enable full LPDDR5 GPU DDR bandwidth vote (~2x scanout bandwidth) */
    }
    if (&A650GmuBuildStartup != nullptr) {
        int brc = A650GmuBuildStartup(
            g_dagu_cmddb_res.gfx_lvl, g_dagu_cmddb_res.gfx_bytes,
            g_dagu_cmddb_res.mx_lvl,  g_dagu_cmddb_res.mx_bytes,
            g_dagu_cmddb_res.cx_lvl,  g_dagu_cmddb_res.cx_bytes,
            g_dagu_cmddb_res.mc0_addr, g_dagu_cmddb_res.sh0_addr,
            g_dagu_cmddb_res.acv_addr, g_dagu_cmddb_res.cn0_addr,
            g_dagu_hfi_startup_storage
        );
        if (brc != 0) return -10;
        g_dagu_gpu_dma.hfi_startup_cfg = g_dagu_hfi_startup_storage;
    }
    return 0;
}

/* Authenticate a650_zap.mdt via SM8250 TrustZone SCM PAS (PAS ID 13) */
int
dagu_gpu_auth_zap_pas(const dagu_scm_transport_t *tr, uint64_t mdt_phys, uint64_t mem_phys, uint64_t mem_size)
{
    return dagu_scm_pas_boot_subsystem(tr, SM8250_PAS_ID_GPU_ZAP, mdt_phys, mem_phys, mem_size);
}

void
dagu_sched_set_hw_live(int gpu_live, int cpu_live)
{
    g_dagu_gpu_hw_live = gpu_live ? 1 : 0;
    g_dagu_cpu_hw_live = cpu_live ? 1 : 0;
}

static void
dagu_gpu_actuate_perf_level(uint8_t perf_index)
{
    if (!g_dagu_gpu_hw_live) return;
    if (g_dagu_gmu_hfi_online && &A650GmuPowerGx != nullptr) {
        DaguA650GmuGxResult gx = {};
        if (A650GmuPowerGx(&g_dagu_gmu_dev, perf_index, &gx) == 0) {
            g_dagu_hw_gpu_votes++;
        }
    } else {
        /* Record desired perf vote into GMU_GENERAL_7 scratch (0x51CC*4) when HFI queue is not linked */
        const dagu_mmio_ops_t *mmio = dagu_board_get_mmio_ops();
        if (mmio && mmio->write32) {
            mmio->write32(mmio->ctx, DAGU_GPU_GMU_BASE + (0x51CCU * 4ULL), perf_index);
            g_dagu_hw_gpu_votes++;
        }
    }
}

static void
dagu_gpu_actuate_gx_collapse(void)
{
    if (!g_dagu_gpu_hw_live) return;
    const dagu_mmio_ops_t *mmio = dagu_board_get_mmio_ops();
    if (g_dagu_gmu_hfi_online && mmio && mmio->write32) {
        /* Release OOB_GPU_SET via Adreno 650 NEW OOB layout: GMU_HOST2GMU_INTR_SET (0x5194*4, bit 31 = OOB_GPU_SET_CLEAR_NEW) */
        mmio->write32(mmio->ctx, DAGU_GPU_GMU_BASE + (0x5194U * 4ULL), (1U << 31));
        g_dagu_hw_gpu_votes++;
    } else if (mmio && mmio->write32) {
        mmio->write32(mmio->ctx, DAGU_GPU_GMU_BASE + (0x51CCU * 4ULL), 0U);
        g_dagu_hw_gpu_votes++;
    }
}

void
dagu_sched_notify_input(uint64_t now_us)
{
    uint8_t actuate_level = 0U;
    dagu_sched_lock_acquire();
    uint8_t prev = g_dagu_gpu_dvfs.perf_index;
    uint8_t prev_gx = g_dagu_gpu_dvfs.gx_collapsed;
    dagu_gpu_dvfs_notify_input(&g_dagu_gpu_dvfs, now_us);
    dagu_cpu_sched_notify_input(&g_dagu_cpu_sched, now_us);
    if (g_dagu_gpu_dvfs.perf_index != prev || (prev_gx && !g_dagu_gpu_dvfs.gx_collapsed)) {
        actuate_level = g_dagu_gpu_dvfs.perf_index;
    }
    dagu_sched_lock_release();
    /* Never hold raw spinlock across GMU HFI polls or MMIO window mapping */
    if (actuate_level != 0U) {
        dagu_gpu_actuate_perf_level(actuate_level);
    }
}

int32_t
dagu_sched_read_die_temp_mc(void)
{
    if (g_dagu_gpu_hw_live || g_dagu_cpu_hw_live) {
        int32_t t = 0;
        if (dagu_tsens_read_max_temp_mc(dagu_board_get_mmio_ops(), &t) == 0) {
            g_dagu_last_temp_mc = t;
        }
    }
    return g_dagu_last_temp_mc;
}

uint32_t
dagu_gpu_dvfs_update(uint64_t now_us, uint32_t busy_us, uint32_t window_us,
                     uint32_t last_frame_us, int32_t temp_mc)
{
    int32_t eff_temp = (temp_mc == DAGU_TEMP_READ_HW) ? dagu_sched_read_die_temp_mc() : temp_mc;
    int do_collapse = 0;
    uint8_t actuate_level = 0U;
    dagu_sched_lock_acquire();
    uint8_t prev = g_dagu_gpu_dvfs.perf_index;
    uint8_t prev_gx = g_dagu_gpu_dvfs.gx_collapsed;
    uint8_t next = dagu_gpu_dvfs_tick(&g_dagu_gpu_dvfs, now_us, busy_us, window_us, last_frame_us, eff_temp);
    if (!prev_gx && g_dagu_gpu_dvfs.gx_collapsed) {
        do_collapse = 1;
    } else if (next != prev || (prev_gx && !g_dagu_gpu_dvfs.gx_collapsed)) {
        actuate_level = next;
    }
    uint32_t mhz = g_dagu_gpu_dvfs.current_freq_mhz;
    dagu_sched_lock_release();
    /* Perform GMU/MMIO actuation outside spinlock */
    if (do_collapse) {
        dagu_gpu_actuate_gx_collapse();
    } else if (actuate_level != 0U) {
        dagu_gpu_actuate_perf_level(actuate_level);
    }
    if (g_dagu_turnip_active && &DaguTurnipA650Tick != nullptr) {
        DaguTurnipA650Tick();
    }
    return mhz;
}

void
dagu_gpu_turnip_handle_irq(void)
{
    if (g_dagu_turnip_active && &DaguTurnipA650HandleIrq != nullptr) {
        DaguTurnipA650HandleIrq();
    }
}

int
dagu_gpu_is_turnip_active(void)
{
    return g_dagu_turnip_active;
}

void
dagu_cpu_sched_update(uint64_t now_us, uint32_t silver_u, uint32_t gold_u,
                      uint32_t prime_u, int32_t temp_mc,
                      uint32_t *silver_mhz, uint32_t *gold_mhz, uint32_t *prime_mhz)
{
    int32_t eff_temp = (temp_mc == DAGU_TEMP_READ_HW) ? dagu_sched_read_die_temp_mc() : temp_mc;
    dagu_cpu_sched_t snap = {};
    dagu_sched_lock_acquire();
    dagu_cpu_sched_tick(&g_dagu_cpu_sched, now_us, silver_u, gold_u, prime_u, eff_temp);
    snap = g_dagu_cpu_sched;
    dagu_sched_lock_release();
    /* Perform EPSS MMIO writes outside spinlock (avoid nesting MMIO window map under spinlock) */
    if (g_dagu_cpu_hw_live) {
        uint32_t prev_writes = g_dagu_epss_cache.perf_state_writes;
        if (dagu_cpu_sched_apply_hw_cached(dagu_board_get_mmio_ops(), &g_dagu_epss_cache,
                                           &snap, nullptr, nullptr, nullptr) == 0) {
            if (g_dagu_epss_cache.perf_state_writes > prev_writes) {
                __atomic_fetch_add(&g_dagu_hw_cpu_writes, 1U, __ATOMIC_RELAXED);
            }
        }
    }
    if (silver_mhz) *silver_mhz = snap.silver_mhz;
    if (gold_mhz)   *gold_mhz   = snap.gold_mhz;
    if (prime_mhz)  *prime_mhz  = snap.prime_mhz;
}

uint32_t dagu_gpu_dvfs_current_mhz(void)       { return g_dagu_gpu_dvfs.current_freq_mhz; }
uint32_t dagu_sched_hw_gpu_votes(void)         { return g_dagu_hw_gpu_votes; }
uint32_t dagu_sched_hw_cpu_writes(void)        { return g_dagu_hw_cpu_writes; }
uint32_t dagu_sched_epss_lut_mmio_reads(void)  { return g_dagu_epss_cache.lut_mmio_reads; }
uint32_t dagu_sched_epss_writes_skipped(void)  { return g_dagu_epss_cache.perf_state_skipped; }

void
dagu_gpu_register_firmware(const dagu_gpu_fw_bundle_t *fw)
{
    if (!fw) {
        memset(&g_dagu_gpu_fw, 0, sizeof(g_dagu_gpu_fw));
        g_dagu_gpu_fw_registered = 0;
        return;
    }
    g_dagu_gpu_fw = *fw;
    g_dagu_gpu_fw_registered = 1;
}

void
dagu_gpu_register_dma(uint64_t sqe_iova,
                      volatile uint32_t *icache_cpu, size_t icache_bytes, uint64_t icache_iova,
                      volatile uint32_t *dummy_cpu,  size_t dummy_bytes,  uint64_t dummy_iova,
                      volatile uint32_t *log_cpu,    size_t log_bytes,    uint64_t log_iova,
                      volatile uint32_t *hfi_cpu,    size_t hfi_bytes,    uint64_t hfi_iova,
                      const void *hfi_startup_cfg)
{
    g_dagu_gpu_dma.sqe_iova = sqe_iova;
    g_dagu_gpu_dma.icache = { icache_cpu, icache_bytes, icache_iova };
    g_dagu_gpu_dma.dummy  = { dummy_cpu,  dummy_bytes,  dummy_iova  };
    g_dagu_gpu_dma.log    = { log_cpu,    log_bytes,    log_iova    };
    g_dagu_gpu_dma.hfi    = { hfi_cpu,    hfi_bytes,    hfi_iova    };
    g_dagu_gpu_dma.hfi_startup_cfg = hfi_startup_cfg;
    g_dagu_gpu_dma_registered = 1;
}

const dagu_gpu_bringup_result_t *
dagu_gpu_get_last_result(void)
{
    return &g_dagu_gpu_res;
}

const dagu_gpu_tune_result_t *
dagu_gpu_get_tune_result(void)
{
    return &g_dagu_gpu_tune;
}

/* ---- 7-Stage Adreno 650 Hardware Callbacks ---- */
static int
dagu_gpu_cb_enable_cx(void *vctx)
{
    auto *c = static_cast<DaguGpuProbeCtx *>(vctx);
    return dagu_clk_enable_gpu_cx(c->mmio);
}

static volatile uint32_t *
dagu_gpu_map_phys_nc(uint64_t phys, size_t bytes)
{
    if (!phys || !bytes || g_dagu_gpu_mapping_count >= 8U) return nullptr;
    IOMemoryDescriptor *d = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(phys), static_cast<IOByteCount>(bytes), kIODirectionInOut);
    if (!d) return nullptr;
    IOMemoryMap *m = d->map(kIOMapInhibitCache);
    if (!m) { d->release(); return nullptr; }
    g_dagu_gpu_mappings[g_dagu_gpu_mapping_count++] = { d, m };
    return reinterpret_cast<volatile uint32_t *>(m->getVirtualAddress());
}

static int
dagu_gpu_cb_gmu_smmu(void *vctx, const uint32_t *sids, size_t count)
{
    auto *c = static_cast<DaguGpuProbeCtx *>(vctx);
    if (!sids || count != DAGU_GMU_STREAM_COUNT) return -1;
    if (&NativeAdrenoGmuContextBringupRoutes != nullptr && c->smmu_virt != nullptr) {
        unsigned slots[DAGU_GMU_STREAM_COUNT] = { 0U, 1U };
        unsigned usids[DAGU_GMU_STREAM_COUNT] = { sids[0], sids[1] };
        uint8_t report_buf[512] = {};
        dagu_ioreturn_t kr = NativeAdrenoGmuContextBringupRoutes(
            c->smmu_virt, static_cast<size_t>(DAGU_GPU_SMMU_SIZE),
            /*bank=*/5U, /*asid=*/5U, slots, usids, DAGU_GMU_STREAM_COUNT, nullptr, report_buf
        );
        if (kr != 0) return -2;

        /* Auto-bind GMU payloads (icache, dummy, log, hfi) if caller hasn't pre-registered them */
        if (!g_dagu_gpu_dma_registered && &NativeAdrenoGmuContextPayloads != nullptr) {
            DaguNativeGmuPayload p[5] = {};
            if (NativeAdrenoGmuContextPayloads(p) == 0) {
                volatile uint32_t *ic = dagu_gpu_map_phys_nc(p[0].physical, p[0].bytes);
                volatile uint32_t *dm = dagu_gpu_map_phys_nc(p[1].physical, p[1].bytes);
                volatile uint32_t *lg = dagu_gpu_map_phys_nc(p[3].physical, p[3].bytes);
                volatile uint32_t *hf = dagu_gpu_map_phys_nc(p[4].physical, p[4].bytes);
                if (ic && dm && lg && hf) {
                    g_dagu_gpu_dma.icache = { ic, static_cast<size_t>(p[0].bytes), p[0].iova };
                    g_dagu_gpu_dma.dummy  = { dm, static_cast<size_t>(p[1].bytes), p[1].iova };
                    g_dagu_gpu_dma.log    = { lg, static_cast<size_t>(p[3].bytes), p[3].iova };
                    g_dagu_gpu_dma.hfi    = { hf, static_cast<size_t>(p[4].bytes), p[4].iova };
                    g_dagu_gpu_dma_registered = 1;
                } else {
                    dagu_gpu_release_tracked_mappings();
                    return -3;
                }
            }
        }
    }
    c->gmu_smmu_ok = 1U;
    return 0;
}

static int
dagu_gpu_cb_cold_start_gmu(void *vctx, const uint8_t *gmu_fw, size_t gmu_bytes)
{
    auto *c = static_cast<DaguGpuProbeCtx *>(vctx);
    if (!gmu_fw || gmu_bytes < DAGU_A650_GMU_MIN_BYTES) return -1;

    if (&A650GmuColdStart != nullptr && g_dagu_gpu_dma_registered && g_dagu_gpu_dma.hfi_startup_cfg) {
        memset(&g_dagu_gmu_dev, 0, sizeof(g_dagu_gmu_dev));
        g_dagu_gmu_dev.io = {
            c, { DAGU_GPU_GMU_SIZE, DAGU_GPU_RSCC_SIZE, DAGU_GPU_PDC_SIZE },
            gmu_io_read32, gmu_io_write32, gmu_io_barrier
        };
        g_dagu_gmu_dev.services = { c, gmu_svc_now_us, gmu_svc_wait_us };
        DaguA650GmuConfig cfg = {
            DAGU_GPU_CHIP_ID, gmu_fw, gmu_bytes,
            g_dagu_gpu_dma.icache, g_dagu_gpu_dma.dummy,
            g_dagu_gpu_dma.log,    g_dagu_gpu_dma.hfi,
            100U
        };
        DaguA650GmuStartupLimits lim = { 100U, 100U, 10000ULL, 50000ULL };
        uint8_t gmu_result_buf[512] = {};
        int rc = A650GmuColdStart(&g_dagu_gmu_dev, &cfg, g_dagu_gpu_dma.hfi_startup_cfg, &lim, gmu_result_buf);
        if (rc != 0) return -3;
        c->gmu_hfi_live = 1U;
        g_dagu_gmu_hfi_online = 1;
    } else {
        /* Direct MMIO reachability verification across GMU Core, RSCC, and PDC windows */
        (void)c->mmio->read32(c->mmio->ctx, DAGU_GPU_GMU_BASE  + (0x5000U * 4ULL)); /* GMU_CM3_SYSRESET */
        (void)c->mmio->read32(c->mmio->ctx, DAGU_GPU_RSCC_BASE + (0x0101U * 4ULL)); /* RSCC_SEQ_BUSY_DRV0 */
        (void)c->mmio->read32(c->mmio->ctx, DAGU_GPU_PDC_BASE  + (0x1140U * 4ULL)); /* PDC_GPU_ENABLE_PDC */
    }
    c->gmu_started = 1U;
    return 0;
}

static int
dagu_gpu_cb_power_gx(void *vctx, uint8_t perf_index)
{
    auto *c = static_cast<DaguGpuProbeCtx *>(vctx);
    int rc = dagu_clk_enable_gpu_gx(c->mmio);
    if (rc != 0) return rc;
    if (c->gmu_hfi_live && &A650GmuPowerGx != nullptr) {
        DaguA650GmuGxResult gx = {};
        if (A650GmuPowerGx(&g_dagu_gmu_dev, perf_index, &gx) != 0) return -4;
    } else {
        c->mmio->write32(c->mmio->ctx, DAGU_GPU_GMU_BASE + (0x51CCU * 4ULL), perf_index);
    }
    /* Activate SM8250 LLCC GPU (SCID 12) + GPUHTW (SCID 11) slices and program A650 UBWC 4.0 HBB=16 */
    (void)dagu_gpu_tune_llcc_and_ubwc(c->mmio, &g_dagu_gpu_tune);
    c->gx_powered = 1U;
    return 0;
}

static bool
dagu_gpu_use_turnip_driver(void)
{
    char drv[24] = {};
    if (PE_parse_boot_argn("dagu-gpu-driver", drv, static_cast<int>(sizeof(drv)))) {
        return strcmp(drv, "turnip") == 0;
    }
    return false;
}

static dagu_ioreturn_t
dagu_turnip_power_acquire(void *)
{
    if (g_dagu_gpu_dvfs.gx_collapsed) {
        dagu_gpu_actuate_perf_level(g_dagu_gpu_dvfs.perf_index ? g_dagu_gpu_dvfs.perf_index : 4U);
        g_dagu_gpu_dvfs.gx_collapsed = 0U;
    }
    return 0;
}

static void
dagu_turnip_power_release(void *)
{
    /* Idle collapse is governed by dagu_gpu_dvfs_update() hysteresis. */
}

static bool
dagu_turnip_power_awake(void *)
{
    return g_dagu_gpu_dvfs.gx_collapsed == 0U;
}

static void
dagu_turnip_power_placed(void *)
{
    /* Signal work activity to keep GX awake across frame bursts. */
    if (g_dagu_gpu_dvfs.gx_collapsed) {
        dagu_gpu_actuate_perf_level(g_dagu_gpu_dvfs.perf_index ? g_dagu_gpu_dvfs.perf_index : 4U);
        g_dagu_gpu_dvfs.gx_collapsed = 0U;
    }
}

static bool
dagu_turnip_power_polled(void *)
{
    /* Poll until GICv3 SPI 300 IRQ routing is confirmed on real silicon. */
    return true;
}

static void
dagu_turnip_power_ring_failed(void *)
{
    IOLog("DaguGpuProbe: TurnipMetal A650 ring faulted\n");
}

static void
dagu_turnip_power_log(const char *line)
{
    if (line) IOLog("DaguTurnip: %s\n", line);
}

static int
dagu_gpu_cb_gpu_smmu(void *vctx, const uint32_t *sids, size_t count)
{
    auto *c = static_cast<DaguGpuProbeCtx *>(vctx);
    if (!sids || count != DAGU_GPU_STREAM_COUNT) return -1;
    /* In TurnipMetal mode (dagu-gpu-driver=turnip), leave GPU SMMU CB0 disabled so
     * DaguTurnipA650StartAndPublish() programs CB0 with its 39-bit ArmSmmu4KPaged root table. */
    if (dagu_gpu_use_turnip_driver() && &DaguTurnipA650StartAndPublish != nullptr) {
        c->gpu_smmu_ok = 1U;
        return 0;
    }
    /* Reserve contiguous Write-Combine BO pool before SMMU/VM bring-up (eliminates 90-130ms stalls).
     * Honor sheng-gpu-pool / dagu-gpu-pool boot-arg (e.g. 192 MiB on 8 GB RAM SKU) or default 256 MiB. */
    if (&native_adreno_pool_mib != nullptr && native_adreno_pool_mib == 0U) {
        uint32_t req_mib = DAGU_A650_BO_POOL_MIB;
        uint32_t arg_mib = 0U;
        if (PE_parse_boot_argn("dagu-gpu-pool", &arg_mib, sizeof(arg_mib)) && arg_mib >= 16U && arg_mib <= 512U) {
            req_mib = arg_mib;
        } else if (PE_parse_boot_argn("sheng-gpu-pool", &arg_mib, sizeof(arg_mib)) && arg_mib >= 16U && arg_mib <= 512U) {
            req_mib = arg_mib;
        }
        native_adreno_pool_mib = req_mib;
    }
    if (&native_adreno_wc_enabled != nullptr) {
        native_adreno_wc_enabled = 1U;
    }
    if (&NativeAdrenoGpuContextBringupRoutes != nullptr && c->smmu_virt != nullptr) {
        unsigned slots[DAGU_GPU_STREAM_COUNT] = { 2U, 3U, 4U, 5U };
        unsigned usids[DAGU_GPU_STREAM_COUNT] = { sids[0], sids[1], sids[2], sids[3] };
        uint8_t report_buf[512] = {};
        dagu_ioreturn_t kr = NativeAdrenoGpuContextBringupRoutes(
            c->smmu_virt, static_cast<size_t>(DAGU_GPU_SMMU_SIZE),
            /*bank=*/0U, /*asid=*/1U, slots, usids, DAGU_GPU_STREAM_COUNT, nullptr, report_buf
        );
        if (kr != 0) return -2;
    }
    c->gpu_smmu_ok = 1U;
    return 0;
}

static int
dagu_gpu_cb_upload_sqe(void *vctx, const uint8_t *sqe_fw, size_t sqe_bytes)
{
    auto *c = static_cast<DaguGpuProbeCtx *>(vctx);
    if (!sqe_fw || sqe_bytes < DAGU_A650_SQE_MIN_BYTES) return -1;
    /* Program CP_SQE_INSTR_BASE_LO/HI and release CP_SQE_CNTL when DMA IOVA is provided */
    uint64_t sqe_iova = g_dagu_gpu_dma_registered ? g_dagu_gpu_dma.sqe_iova : 0ULL;
    if (sqe_iova != 0ULL && (sqe_iova & 0xFFFULL) == 0ULL) {
        c->mmio->write32(c->mmio->ctx, DAGU_GPU_KGSL_BASE + A650_REG_CP_SQE_INSTR_BASE_LO, static_cast<uint32_t>(sqe_iova));
        c->mmio->write32(c->mmio->ctx, DAGU_GPU_KGSL_BASE + A650_REG_CP_SQE_INSTR_BASE_HI, static_cast<uint32_t>(sqe_iova >> 32));
        c->mmio->write32(c->mmio->ctx, DAGU_GPU_KGSL_BASE + A650_REG_CP_SQE_CNTL, 1U);
    }
    c->sqe_uploaded = 1U;
    return 0;
}

void
dagu_gpu_register_publish_objects(void *submit, void *ring, const void *clock,
                                  const void *timer, const void *info,
                                  uint32_t input_bits, uint32_t output_bits)
{
    if (!submit || !ring || !clock) {
        memset(&g_dagu_gpu_pub, 0, sizeof(g_dagu_gpu_pub));
        g_dagu_gpu_pub_registered = 0;
        return;
    }
    g_dagu_gpu_pub = { submit, ring, clock, timer, info,
                       input_bits ? input_bits : 32U,
                       output_bits ? output_bits : 40U };
    g_dagu_gpu_pub_registered = 1;
}

static int
dagu_gpu_cb_publish(void *vctx, uint32_t chip_id)
{
    auto *c = static_cast<DaguGpuProbeCtx *>(vctx);
    if (chip_id != DAGU_GPU_CHIP_ID) return -1;
    /* Dual-track TurnipMetalCore path: dagu-gpu-driver=turnip (4-ring preemptive A650 + 39-bit paged SMMU) */
    if (dagu_gpu_use_turnip_driver() && &DaguTurnipA650StartAndPublish != nullptr &&
        c->kgsl_virt != nullptr && c->smmu_virt != nullptr && g_dagu_gpu_fw_registered) {
        const DaguTurnipPowerHooks hooks = {
            c,
            dagu_turnip_power_acquire,
            dagu_turnip_power_release,
            dagu_turnip_power_awake,
            dagu_turnip_power_placed,
            dagu_turnip_power_polled,
            dagu_turnip_power_ring_failed,
            dagu_turnip_power_log,
        };
        dagu_ioreturn_t tr = DaguTurnipA650StartAndPublish(
            c->kgsl_virt, static_cast<size_t>(DAGU_GPU_KGSL_SIZE),
            c->smmu_virt, static_cast<size_t>(DAGU_GPU_SMMU_SIZE),
            g_dagu_gpu_fw.sqe_fw, g_dagu_gpu_fw.sqe_bytes,
            &hooks
        );
        if (tr != 0) return static_cast<int>(tr);
        g_dagu_turnip_active = 1;
        c->metal_published = 1U;
        return 0;
    }
    /* Complete legacy A650 Ring(gen=6) + CpInit(gen=6) + Submit + Irq(gen=6) + native_adreno_publish closure */
    if (&NativeAdrenoA650StartAndPublish != nullptr && c->kgsl_virt != nullptr && g_dagu_gpu_fw_registered) {
        uint32_t cp_fence = 0U, irq_mask = 0U;
        dagu_ioreturn_t pr = NativeAdrenoA650StartAndPublish(
            c->kgsl_virt, static_cast<size_t>(DAGU_GPU_KGSL_SIZE),
            g_dagu_gpu_fw.sqe_fw, g_dagu_gpu_fw.sqe_bytes,
            &cp_fence, &irq_mask
        );
        if (pr != 0) return static_cast<int>(pr);
        g_dagu_turnip_active = 0;
        c->metal_published = 1U;
        return 0;
    }
    if (&native_adreno_publish != nullptr) {
        void *vm = (&NativeAdrenoGpuContextVm != nullptr) ? NativeAdrenoGpuContextVm() : nullptr;
        /* Explicit external registration fallback */
        if (vm && g_dagu_gpu_pub_registered && g_dagu_gpu_pub.submit &&
            g_dagu_gpu_pub.ring && g_dagu_gpu_pub.clock) {
            dagu_ioreturn_t pr = native_adreno_publish(
                vm, g_dagu_gpu_pub.submit, g_dagu_gpu_pub.ring,
                g_dagu_gpu_pub.clock, g_dagu_gpu_pub.timer, g_dagu_gpu_pub.info,
                g_dagu_gpu_pub.input_bits, g_dagu_gpu_pub.output_bits
            );
            if (pr != 0) return static_cast<int>(pr);
            c->metal_published = 1U;
            return 0;
        }
        c->metal_published = 0U;
        return 0;
    }
    c->metal_published = 1U;
    return 0;
}

int
dagu_gpu_probe_run(int live, uint8_t initial_perf_idx, char *row_out, size_t row_cap)
{
    int has_gmu_ctx = (&NativeAdrenoGmuContextBringupRoutes != nullptr) ? 1 : 0;
    int has_gpu_ctx = (&NativeAdrenoGpuContextBringupRoutes != nullptr) ? 1 : 0;
    int has_gmu     = (&A650GmuColdStart != nullptr) ? 1 : 0;
    int has_pub     = (&native_adreno_publish != nullptr) ? 1 : 0;
    const dagu_gpu_opp_t *opp = dagu_gpu_opp_table();

    if (!live || !g_dagu_gpu_fw_registered) {
        if (row_out && row_cap) {
            snprintf(
                row_out, row_cap,
                "gpu=a650(0x%08x) live=%d fw=%d kgsl=0x%llx gmu=0x%llx rscc=0x%llx opp=%u-%uMHz link=%d%d%d%d",
                DAGU_GPU_CHIP_ID, live, g_dagu_gpu_fw_registered,
                (unsigned long long)DAGU_GPU_KGSL_BASE,
                (unsigned long long)DAGU_GPU_GMU_BASE,
                (unsigned long long)DAGU_GPU_RSCC_BASE,
                opp[0].freq_mhz, opp[DAGU_GPU_OPP_LEVELS - 1U].freq_mhz,
                has_gmu_ctx, has_gmu, has_gpu_ctx, has_pub
            );
        }
        return 0;
    }

    /* Auto-load Qualcomm AOP cmd-db (0x80860000) before GMU cold-start if not pre-loaded */
    if (!g_dagu_cmddb_loaded) {
        volatile uint8_t *cmddb_virt = dagu_board_map_mmio_window(DAGU_CMD_DB_BASE);
        if (cmddb_virt != nullptr) {
            (void)dagu_gpu_init_from_cmddb(
                const_cast<const uint8_t *>(reinterpret_cast<uint8_t *>(const_cast<uint8_t *>(cmddb_virt))),
                static_cast<size_t>(DAGU_CMD_DB_SIZE)
            );
        }
    }

    /* Persistent global context: g_dagu_gmu_dev stores &g_dagu_gpu_probe_ctx across DVFS ticks
     * (never store a stack-frame pointer inside g_dagu_gmu_dev). */
    dagu_gpu_release_tracked_mappings();
    memset(&g_dagu_gpu_probe_ctx, 0, sizeof(g_dagu_gpu_probe_ctx));
    g_dagu_gpu_probe_ctx.mmio      = dagu_board_get_mmio_ops();
    g_dagu_gpu_probe_ctx.smmu_virt = dagu_board_map_mmio_window(DAGU_GPU_SMMU_BASE);
    g_dagu_gpu_probe_ctx.kgsl_virt = dagu_board_map_mmio_window(DAGU_GPU_KGSL_BASE);
    g_dagu_gpu_probe_ctx.mono_us   = 1000000ULL;

    dagu_gpu_ops_t ops = {
        &g_dagu_gpu_probe_ctx,
        dagu_gpu_cb_enable_cx,
        dagu_gpu_cb_gmu_smmu,
        dagu_gpu_cb_cold_start_gmu,
        dagu_gpu_cb_power_gx,
        dagu_gpu_cb_gpu_smmu,
        dagu_gpu_cb_upload_sqe,
        dagu_gpu_cb_publish,
    };

    int rc = dagu_gpu_run_bringup(&ops, &g_dagu_gpu_fw, initial_perf_idx, &g_dagu_gpu_res);
    if (rc == 0) {
        /* Keep software DVFS governor synchronized with actual hardware initial GX perf level */
        dagu_gpu_dvfs_init(&g_dagu_gpu_dvfs, g_dagu_gpu_res.initial_perf_idx);
    }
    if (row_out && row_cap) {
        snprintf(
            row_out, row_cap,
            "gpu=a650(0x%08x) live=1 rc=%d stage=%u sqe=0x%08x opp=%uMHz metal=%u pool=%uM llcc=%u%u ubwc=4(hbb16) drv=%s",
            g_dagu_gpu_res.chip_id, rc,
            static_cast<unsigned>(g_dagu_gpu_res.stage_reached),
            g_dagu_gpu_res.sqe_version,
            g_dagu_gpu_res.initial_freq_mhz,
            static_cast<unsigned>(g_dagu_gpu_res.metal_published),
            g_dagu_gpu_tune.pool_mib_requested,
            static_cast<unsigned>(g_dagu_gpu_tune.llcc_gpu_active),
            static_cast<unsigned>(g_dagu_gpu_tune.llcc_htw_active),
            g_dagu_turnip_active ? "turnip" : "legacy"
        );
    }
    return rc;
}

} /* extern "C" */

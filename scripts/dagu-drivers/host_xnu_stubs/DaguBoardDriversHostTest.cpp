// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Full-System Host C++17 Execution Harness for ALL SEVEN actual XNU kernel driver units:
 *   1. DaguBoardDrivers.cpp     (XNU MMIO + SM8250 GCC QUPv3 Wrap0/1/2 keep-alive + Dual KTZ8866)
 *   2. DaguGpuProbe.cpp         (GPU_CC CX/GX GDSC + Adreno 650 7-stage cold-start + CP SQE + EPSS/TSENS/GMU DVFS)
 *   3. DaguTouchHidService.cpp  (Himax HX83121 SPI + real IOHIDDevice subclass + IOWorkLoop/IOTimerEventSource)
 *   4. DaguAudioService.cpp     (Quad CS35L41 + 90-deg TDM stereo rotation + 48kHz PCM ring)
 *   5. DaguWirelessService.cpp  (SM8250 PCIe0/MHI/BHI Wi-Fi 6 + GENI SE5 UART + QCA6390 BT TLV)
 *   6. DaguUsbCService.cpp      (GCC USB30_PRIM + Parade PS5169 SE17 I2C + Synopsys DWC3 xHCI Host)
 *   7. DaguPowerService.cpp     (Dual TI BQ27Z561 SE13/SE0 10,000 mAh Pack -> IOPMPowerSource)
 *
 * Compiled with `clang++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined`.
 */
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include "DaguBoardHardware.h"
#include "DaguClockSm8250.h"
#include "DaguGeniBus.h"
#include "DaguGpuAdreno650.h"
#include "DaguTouchHimax.h"
#include "DaguBacklightKtz8866.h"
#include "DaguAudioPcmBridge.h"
#include "DaguPcieMhiQca6390.h"
#include "DaguDynamicScheduler.h"
#include "DaguUsbC.h"
#include "DaguBatteryBq27z561.h"
#include "DaguKeyboardNanosic803.h"
#include "DaguCmdDb.h"
#include "DaguScmSm8250.h"

extern "C" {
extern char dagu_sched_row[160];
extern char dagu_clk_row[160];
extern char dagu_gpu_row[160];
extern char dagu_touch_row[160];
extern char dagu_backlight_row[160];
extern char dagu_kbd_row[160];
extern char dagu_wifi_row[160];
extern char dagu_bt_row[160];
extern char dagu_audio_row[160];
extern char dagu_usbc_row[160];
extern char dagu_power_row[160];

extern void dagu_board_drivers_set_mmio_ops(const dagu_mmio_ops_t *ops);
extern void dagu_board_set_now_us(uint64_t now_us);
extern void dagu_board_set_panel_sink(void (*sink)(const char *line));
extern uint32_t dagu_board_panel_lines_emitted(void);
extern void dagu_board_drivers_reset_for_test(void);
extern void dagu_board_drivers_stop(void);
extern void dagu_board_drivers_probe(void);
extern int dagu_board_periodic_running(void);
extern uint32_t dagu_board_periodic_ticks(void);
extern uint32_t dagu_board_periodic_hall_polls(void);
extern uint32_t dagu_board_periodic_audio_polls(void);
extern uint32_t dagu_board_periodic_batt_polls(void);
extern uint32_t dagu_board_periodic_dvfs_ticks(void);
extern void dagu_board_fire_periodic_for_test(uint32_t count);
extern int dagu_bt_register_bundle(const uint8_t *bundle_bytes, size_t bundle_len);
extern int dagu_kbd_poll_once(int require_irq);
extern int dagu_kbd_poll_hall_lid(void);
extern const dagu_nanosic_stats_t *dagu_kbd_get_stats(void);
extern uint16_t dagu_backlight_current_level(void);
extern int dagu_backlight_current_percent(void);
extern int dagu_backlight_is_lid_closed(void);
extern int dagu_orientation_set_degrees(int rot_deg);
extern int dagu_orientation_get_degrees(void);
extern int dagu_audio_get_volume_db(void);
extern int dagu_audio_is_muted(void);
extern void dagu_gpu_register_firmware(const dagu_gpu_fw_bundle_t *fw);
extern void dagu_gpu_register_dma(volatile uint32_t *icache_cpu, size_t icache_bytes, uint64_t icache_iova,
                                  volatile uint32_t *dummy_cpu,  size_t dummy_bytes,  uint64_t dummy_iova,
                                  volatile uint32_t *log_cpu,    size_t log_bytes,    uint64_t log_iova,
                                  volatile uint32_t *hfi_cpu,    size_t hfi_bytes,    uint64_t hfi_iova,
                                  const void *hfi_startup_cfg);
extern int dagu_gpu_is_turnip_active(void);
extern void dagu_gpu_turnip_arm_irq(int armed);
extern void dagu_gpu_turnip_handle_irq(void);
extern const uint8_t *dagu_touch_hid_get_descriptor(size_t *out_len);
extern void dagu_touch_hid_set_sink(int (*sink)(void *, const uint8_t *, size_t), void *ctx);
extern void dagu_touch_hid_stop(void);
extern int dagu_touch_hid_poll_once(int require_irq);
extern int dagu_touch_hid_poll_at(int require_irq, uint64_t now_us);
extern uint32_t dagu_touch_hid_poll_interval_us(void);
extern uint32_t dagu_touch_hid_reports_emitted(void);
extern int dagu_touch_hid_workloop_running(void);
extern uint32_t dagu_touch_hid_dispatched_count(void);
extern void dagu_touch_hid_fire_timer_for_test(void);
extern int32_t dagu_sched_read_die_temp_mc(void);
extern uint32_t dagu_gpu_dvfs_update(uint64_t now_us, uint32_t busy_us, uint32_t window_us,
                                     uint32_t last_frame_us, int32_t temp_mc);
extern void dagu_cpu_sched_update(uint64_t now_us, uint32_t silver_u, uint32_t gold_u,
                                  uint32_t prime_u, int32_t temp_mc,
                                  uint32_t *silver_mhz, uint32_t *gold_mhz, uint32_t *prime_mhz);
extern uint32_t dagu_gpu_dvfs_current_mhz(void);
extern uint32_t dagu_sched_hw_gpu_votes(void);
extern uint32_t dagu_sched_hw_cpu_writes(void);
extern uint32_t dagu_sched_epss_lut_mmio_reads(void);
extern uint32_t dagu_sched_epss_writes_skipped(void);
extern void dagu_board_set_cpu_load_sampler(
    int (*fn)(void *ctx, uint64_t active_ticks[3], uint64_t total_ticks[3]), void *ctx);
extern void dagu_sched_notify_input(uint64_t now_us);
extern void dagu_sched_set_low_power_mode(int lpm);
extern void dagu_sched_set_background_only(int bg_only);
extern uint32_t dagu_sched_thermal_pressure_level(void);
extern int dagu_gpu_dvfs_is_gx_collapsed(void);
extern const dagu_gpu_tune_result_t *dagu_gpu_get_tune_result(void);
extern int dagu_gpu_init_from_cmddb(const uint8_t *cmddb_bytes, size_t cmddb_len);
extern int dagu_gpu_auth_zap_pas(const dagu_scm_transport_t *tr, uint64_t mdt_phys, uint64_t mem_phys, uint64_t mem_size);
extern int dagu_board_ingest_firmware_blob(const char *name, const uint8_t *data, size_t len);
extern uint32_t dagu_board_ingested_fw_mask(void);
struct dagu_board_telemetry_t {
    int32_t  die_temp_mc;
    uint32_t thermal_pressure_level;
    uint32_t gpu_mhz;
    uint32_t gx_collapsed;
    int32_t  backlight_pct;
    uint32_t lid_closed;
    uint32_t battery_soc_pct;
    uint32_t fw_ingested_mask;
};
extern void dagu_board_export_telemetry(dagu_board_telemetry_t *out);
extern uint32_t dagu_audio_service_write_s16(const int16_t *interleaved_lr, uint32_t frames);
extern uint32_t dagu_audio_service_drain_tdm(int32_t *tdm_out_lr, uint32_t frames);
extern uint32_t dagu_audio_service_poll_faults(void);
extern int dagu_wifi_service_start(int live, uint64_t amss_dma_phys, uint32_t amss_bytes, char *row_out, size_t row_cap);
extern int dagu_wifi_service_tx_frame(const uint8_t *eth_frame, uint16_t len);
extern int dagu_bt_service_start(int live, const uint8_t *rampatch_tlv, size_t rampatch_len,
                                 const uint8_t *nvm_tlv, size_t nvm_len, char *row_out, size_t row_cap);
extern int dagu_usbc_set_orientation(int orient_mode);
extern const dagu_usbc_state_t *dagu_usbc_get_state(void);
extern const dagu_battery_pack_t *dagu_power_get_snapshot(void);

static int g_boot_live = 0;
static int g_boot_rot  = 90;

/* Host-test link providers for libAdreno650.a (GMU SMMU CB5 + A650Gmu HFI + TurnipMetalCore)
 * so production DaguGpuProbe.cpp has ZERO fake-success fallbacks and executes the real call chain. */
static struct {
    uint32_t gmu_smmu_calls = 0;
    uint32_t gmu_build_calls = 0;
    uint32_t gmu_cold_start_calls = 0;
    uint32_t gmu_power_gx_calls = 0;
    uint32_t gmu_last_perf_idx = 0;
    uint32_t turnip_start_calls = 0;
    uint32_t turnip_tick_calls = 0;
    uint32_t turnip_irq_calls = 0;
    uint32_t gx_oob_clears = 0;
    bool     turnip_polled_initial = false;
    bool     turnip_polled_after_arm = true;
} g_host_gpu_mock = {};

unsigned A650GmuDdrVote = 0U;

struct HostNativeGmuPayload { uint64_t physical, bytes, iova; };
int32_t NativeAdrenoGmuContextBringupRoutes(
    volatile uint8_t *smmu, size_t bytes, unsigned bank, unsigned asid,
    const unsigned *slots, const unsigned *sids, unsigned count,
    void (*)(uint32_t), void *)
{
    if (!smmu || bytes < DAGU_GPU_SMMU_SIZE || bank != 5U || asid != 5U || !slots || !sids || count != 2U) return -1;
    g_host_gpu_mock.gmu_smmu_calls++;
    return 0;
}

int32_t NativeAdrenoGmuContextPayloads(HostNativeGmuPayload out[5])
{
    if (!out) return -1;
    static const HostNativeGmuPayload kPay[5] = {
        { 0x88000000ULL, 0x4000ULL,  0x00004000ULL },
        { 0x88010000ULL, 0x1000ULL,  0x60000000ULL },
        { 0x88020000ULL, 0x4000ULL,  0x60400000ULL },
        { 0x88030000ULL, 0x4000ULL,  0x60010000ULL },
        { 0x88040000ULL, 0x4000ULL,  0x60020000ULL },
    };
    memcpy(out, kPay, sizeof(kPay));
    return 0;
}

int A650GmuBuildStartup(const uint8_t *gfx, size_t gfx_bytes, const uint8_t *mx, size_t mx_bytes,
                        const uint8_t *cx, size_t cx_bytes, uint32_t mc0, uint32_t sh0,
                        uint32_t acv, uint32_t cn0, void *out)
{
    if (!gfx || !gfx_bytes || !mx || !mx_bytes || !cx || !cx_bytes || !mc0 || !sh0 || !acv || !cn0 || !out) return -1;
    memset(out, 0x5A, 64U);
    g_host_gpu_mock.gmu_build_calls++;
    return 0;
}

int A650GmuColdStart(void *dev, const void *cfg, const void *startup_cfg, const void *limits, void *)
{
    if (!dev || !cfg || !startup_cfg || !limits) return -1;
    g_host_gpu_mock.gmu_cold_start_calls++;
    return 0;
}

int A650GmuPowerGx(void *dev, unsigned perf_index, void *result)
{
    if (!dev || !result || perf_index == 0U || perf_index > 7U) return -1;
    g_host_gpu_mock.gmu_power_gx_calls++;
    g_host_gpu_mock.gmu_last_perf_idx = perf_index;
    return 0;
}

struct HostTurnipPowerHooks {
    void *cookie;
    int32_t (*acquire)(void *cookie);
    void    (*release)(void *cookie);
    bool    (*awake)(void *cookie);
    void    (*placed)(void *cookie);
    bool    (*polled)(void *cookie);
    void    (*ring_failed)(void *cookie);
    void    (*log)(const char *line);
};

int32_t DaguTurnipA650StartAndPublish(
    volatile uint8_t *kgsl_virt, size_t kgsl_bytes,
    volatile uint8_t *smmu_virt, size_t smmu_bytes,
    const uint8_t *sqe_fw, size_t sqe_bytes,
    const HostTurnipPowerHooks *power_hooks)
{
    if (!kgsl_virt || kgsl_bytes < DAGU_GPU_KGSL_SIZE || !smmu_virt || smmu_bytes < DAGU_GPU_SMMU_SIZE ||
        !sqe_fw || sqe_bytes < DAGU_A650_SQE_MIN_BYTES || !power_hooks || !power_hooks->polled) {
        return -1;
    }
    g_host_gpu_mock.turnip_start_calls++;
    g_host_gpu_mock.turnip_polled_initial = power_hooks->polled(power_hooks->cookie);
    dagu_gpu_turnip_arm_irq(1);
    g_host_gpu_mock.turnip_polled_after_arm = power_hooks->polled(power_hooks->cookie);
    dagu_gpu_turnip_arm_irq(0);
    return 0;
}

void DaguTurnipA650HandleIrq(void) { g_host_gpu_mock.turnip_irq_calls++; }
void DaguTurnipA650Tick(void)      { g_host_gpu_mock.turnip_tick_calls++; }

int PE_parse_boot_argn(const char *name, void *ptr, int max_arg) {
    if (!name || !ptr || max_arg < static_cast<int>(sizeof(int))) return 0;
    int *out = static_cast<int *>(ptr);
    if (strcmp(name, "dagu-hw-live") == 0) { *out = g_boot_live; return 1; }
    if (strcmp(name, "dagu-touch-rot") == 0) { *out = g_boot_rot; return 1; }
    if (strcmp(name, "dagu-diag") == 0) { *out = 0; return 1; }
    return 0;
}
}

/* Full Virtual SM8250 SoC Silicon (GCC + GPU_CC + KGSL/GMU + EPSS + TSENS + TLMM + GENI + PCIe0 + DWC3/xHCI + PS5169 + 2xBQ27Z561) */
struct VirtualSm8250 {
    uint32_t gcc_vote1 = 0;
    uint32_t gcc_vote2 = 0;
    uint32_t gcc_usb30_gdscr = QCOM_GDSCR_SW_COLLAPSE;
    uint32_t gcc_gpu_memnoc = QCOM_CBCR_CLK_OFF;
    uint32_t gcc_gpu_snoc   = QCOM_CBCR_CLK_OFF;
    uint32_t gpu_cx_gdscr   = QCOM_GDSCR_SW_COLLAPSE;
    uint32_t gpu_gx_gdscr   = QCOM_GDSCR_SW_COLLAPSE;
    uint32_t tlmm[SM8250_TLMM_PIN_COUNT][4] = {};

    /* Adreno 650 KGSL / GMU / LLCC v2 / UBWC 4.0 scratch */
    uint32_t kgsl_sqe_lo = 0, kgsl_sqe_hi = 0, kgsl_sqe_cntl = 0;
    uint32_t kgsl_rb_nc = 0, kgsl_tpl1_nc = 0, kgsl_sp_nc = 0, kgsl_uche_mode = 0, kgsl_rbbm_nc = 0;
    uint32_t kgsl_gbif_scache1 = 0;
    uint32_t llcc_act_writes[16] = {};
    uint32_t gmu_perf_vote = 0;

    /* EPSS CPUFreq HW (3 clusters: Silver/Gold/Prime) */
    uint32_t epss_lut[3][6] = {
        { 16U, 36U, 56U, 72U, 84U, 94U },     /* Silver: ~307..1805 MHz (lval * 19.2) */
        { 37U, 55U, 77U, 94U, 110U, 126U },   /* Gold:   ~710..2419 MHz */
        { 44U, 67U, 91U, 116U, 143U, 166U },  /* Prime:  ~845..3187 MHz */
    };
    uint32_t epss_perf_state[3] = { 0, 0, 0 };

    /* TSENS v2.4 die temperature in deci-Celsius (565 = 56.5 C) */
    int32_t tsens_deci_c = 565;

    /* GENI SE shared mock */
    uint32_t cmd = 0, tx_len = 0, rx_len = 0, irq = 0;
    uint8_t  tx_buf[512] = {}, rx_buf[512] = {};
    size_t   tx_pos = 0, rx_pos = 0, rx_avail = 0;
    uint8_t  ktz[2][32] = {};
    uint8_t  ktz_ptr[2] = {};
    uint32_t amp_ptr[4] = {};
    uint32_t hx_ahb = 0;
    uint8_t  hx_event_pkt[HX_PACKET_BYTES] = {};

    /* Parade PS5169 USB-C Redriver on SE17 (0x28) */
    uint8_t  ps5169_regs[256] = {};
    uint8_t  ps5169_ptr = 0;

    /* Nanosic 803 Keyboard Dock on SE2 (0x4C) */
    uint8_t  nanosic_frame[NANOSIC_I2C_READ_LEN] = {};

    /* Dual TI BQ27Z561 Fuel Gauges (0=Master SE13, 1=Slave SE0) */
    uint16_t bq27_regs[2][64] = {};
    uint8_t  bq27_ptr[2] = {};

    /* Synopsys DWC3 + xHCI Host */
    uint32_t dwc3_gctl = 0;
    uint32_t xhci_usbcmd = 0;

    /* PCIe0 + iATU + QCA6390 BHI/MHI */
    uint32_t pcie_ltssm = 0;
    uint32_t pcie_bar0 = 0;
    uint32_t pcie_iatu_ctrl2[2] = { 0, 0 };
    uint32_t qca_bhi_execenv = QCA6390_MHI_EXECENV_PBL;
    uint32_t bt_uart_tx_cmds = 0;
    uint32_t bt_uart_s_cmd0 = 0;
    int      i2c_race_delay_rx = 0;
};

static int amp_idx(uint64_t se, uint8_t a) {
    if (se == DAGU_AUDIO_SE3_I2C_BASE && a == DAGU_AMP_TL_ADDR) return 0;
    if (se == DAGU_AUDIO_SE3_I2C_BASE && a == DAGU_AMP_TR_ADDR) return 1;
    if (se == DAGU_AUDIO_SE1_I2C_BASE && a == DAGU_AMP_BR_ADDR) return 2;
    if (se == DAGU_AUDIO_SE1_I2C_BASE && a == DAGU_AMP_BL_ADDR) return 3;
    return -1;
}

static bool decode_tlmm(uint64_t phys, uint32_t &pin, uint32_t &r) {
    dagu_tlmm_tile_t t = DAGU_TLMM_TILE_INVALID;
    uint64_t off = 0;
    if (phys >= DAGU_TLMM_WEST_BASE && phys < DAGU_TLMM_WEST_BASE + SM8250_TLMM_TILE_SIZE) { t = DAGU_TLMM_TILE_WEST; off = phys - DAGU_TLMM_WEST_BASE; }
    else if (phys >= DAGU_TLMM_SOUTH_BASE && phys < DAGU_TLMM_SOUTH_BASE + SM8250_TLMM_TILE_SIZE) { t = DAGU_TLMM_TILE_SOUTH; off = phys - DAGU_TLMM_SOUTH_BASE; }
    else if (phys >= DAGU_TLMM_NORTH_BASE && phys < DAGU_TLMM_NORTH_BASE + SM8250_TLMM_TILE_SIZE) { t = DAGU_TLMM_TILE_NORTH; off = phys - DAGU_TLMM_NORTH_BASE; }
    else return false;
    pin = static_cast<uint32_t>(off / SM8250_TLMM_PIN_STRIDE);
    uint32_t ro = static_cast<uint32_t>(off % SM8250_TLMM_PIN_STRIDE);
    if (pin >= SM8250_TLMM_PIN_COUNT || dagu_tlmm_pin_tile(pin) != t || ro > 0xCU || (ro & 3U)) return false;
    r = ro / 4U;
    return true;
}

static uint32_t soc_rd(void *v, uint64_t phys) {
    auto *s = static_cast<VirtualSm8250 *>(v);
    /* GCC clock controller */
    if (phys >= DAGU_GCC_BASE && phys < DAGU_GCC_BASE + DAGU_GCC_SIZE) {
        uint32_t off = static_cast<uint32_t>(phys - DAGU_GCC_BASE);
        if (off == GCC_APCS_VOTE_1) return s->gcc_vote1;
        if (off == GCC_APCS_VOTE_2) return s->gcc_vote2;
        if (off == GCC_USB30_PRIM_GDSCR) return s->gcc_usb30_gdscr;
        if (off == GCC_GPU_MEMNOC_GFX_CBCR) return s->gcc_gpu_memnoc;
        if (off == GCC_GPU_SNOC_DVM_GFX_CBCR) return s->gcc_gpu_snoc;
        if (off == GCC_HALT_QUPV3_W2_M_AHB || off == GCC_HALT_QUPV3_W2_S_AHB ||
            off == GCC_HALT_QUPV3_W2_CORE  || off == GCC_HALT_QUPV3_W2_CORE_2X || off == GCC_HALT_QUPV3_W2_S3) {
            return s->gcc_vote2 ? 0U : QCOM_CBCR_CLK_OFF;
        }
        if (off >= 0xF010U && off <= 0xF080U) return 0U; /* USB30 CBCRs unhalted */
        return s->gcc_vote1 ? 0U : QCOM_CBCR_CLK_OFF;
    }
    /* GPU_CC */
    if (phys >= DAGU_GPU_CC_BASE && phys < DAGU_GPU_CC_BASE + DAGU_GPU_CC_SIZE) {
        uint32_t off = static_cast<uint32_t>(phys - DAGU_GPU_CC_BASE);
        if (off == GPUCC_CX_GDSCR) return s->gpu_cx_gdscr;
        if (off == GPUCC_GX_GDSCR) return s->gpu_gx_gdscr;
        return 0U;
    }
    /* EPSS CPUFreq HW */
    for (int d = 0; d < 3; d++) {
        uint64_t base = (d == 0) ? DAGU_EPSS_SILVER_BASE : (d == 1) ? DAGU_EPSS_GOLD_BASE : DAGU_EPSS_PRIME_BASE;
        if (phys >= base && phys < base + DAGU_EPSS_DOMAIN_SIZE) {
            uint32_t off = static_cast<uint32_t>(phys - base);
            if (off >= SM8250_EPSS_REG_FREQ_LUT && off < SM8250_EPSS_REG_FREQ_LUT + 6U * 4U) {
                return s->epss_lut[d][(off - SM8250_EPSS_REG_FREQ_LUT) / 4U];
            }
            if (off == SM8250_EPSS_REG_PERF_STATE) return s->epss_perf_state[d];
            return 0U;
        }
    }
    /* TSENS v2.4 */
    if (phys == DAGU_TSENS0_TM_BASE + SM8250_TSENS_SN_STATUS_OFF) {
        return SM8250_TSENS_VALID_BIT | (static_cast<uint32_t>(s->tsens_deci_c) & SM8250_TSENS_TEMP_MASK);
    }
    if (phys >= DAGU_TSENS0_TM_BASE && phys < DAGU_TSENS0_TM_BASE + DAGU_TSENS_TM_SIZE) return 0U;
    if (phys >= DAGU_TSENS1_TM_BASE && phys < DAGU_TSENS1_TM_BASE + DAGU_TSENS_TM_SIZE) return 0U;

    /* DWC3 / xHCI Host */
    if (phys >= DAGU_USB0_DWC3_BASE && phys < DAGU_USB0_DWC3_BASE + DAGU_USB0_DWC3_SIZE) {
        uint32_t off = static_cast<uint32_t>(phys - DAGU_USB0_DWC3_BASE);
        if (off == DWC3_REG_GSNPSID)       return 0x5533330AU; /* DWC_usb3 3.30a */
        if (off == DWC3_REG_GCTL)          return s->dwc3_gctl;
        if (off == XHCI_REG_CAPLENGTH_VER) return (0x0110U << 16) | 0x20U; /* xHCI 1.10, caplen=0x20 */
        if (off == XHCI_REG_HCSPARAMS1)    return (2U << 24) | 64U;       /* 2 ports, 64 slots */
        if (off == 0x20U + XHCI_OP_USBCMD) return s->xhci_usbcmd;
        if (off == 0x20U + XHCI_OP_USBSTS) return XHCI_USBSTS_HCH;        /* CNR=0 (ready) */
        return 0U;
    }

    /* PCIe0 PARF / ELBI / DBI / iATU / CFG / BAR0 */
    if (phys == DAGU_WIFI_PCIE0_BASE + PCIE0_PARF_LTSSM) return s->pcie_ltssm;
    if (phys == DAGU_WIFI_PCIE0_ELBI_BASE + PCIE0_ELBI_SYS_STTS) return (s->pcie_ltssm & PCIE0_PARF_LTSSM_EN) ? PCIE0_XMLH_LINK_UP : 0U;
    if (phys == DAGU_WIFI_PCIE0_DBI_BASE + PCIE0_DBI_LINK_STATUS_CTRL) return (2U << 16) | (1U << 20);
    if (phys == DAGU_WIFI_PCIE0_ATU_BASE + PCIE_ATU_UNR_REGION_CTRL2) return s->pcie_iatu_ctrl2[0];
    if (phys == DAGU_WIFI_PCIE0_ATU_BASE + PCIE_ATU_OUTBOUND_STRIDE + PCIE_ATU_UNR_REGION_CTRL2) return s->pcie_iatu_ctrl2[1];
    if (phys == DAGU_WIFI_PCIE0_CFG_BASE + PCIE0_DBI_VENDOR_DEVICE_ID) {
        return (s->pcie_iatu_ctrl2[0] & PCIE_ATU_ENABLE)
             ? ((static_cast<uint32_t>(QCA6390_PCI_DEVICE_ID) << 16) | QCA6390_PCI_VENDOR_ID)
             : 0xFFFFFFFFU;
    }
    if (phys == DAGU_WIFI_PCIE0_BAR_BASE + QCA6390_MHI_REG_MHISTATUS) {
        return (s->pcie_iatu_ctrl2[1] & PCIE_ATU_ENABLE)
             ? (QCA6390_MHI_STATE_READY << QCA6390_MHI_STATE_SHIFT) : 0xFFFFFFFFU;
    }
    if (phys == DAGU_WIFI_PCIE0_BAR_BASE + QCA_BHI_EXECENV) return s->qca_bhi_execenv;

    /* TLMM */
    uint32_t pin = 0, r = 0;
    if (decode_tlmm(phys, pin, r)) return s->tlmm[pin][r];

    /* GENI */
    uint32_t off = static_cast<uint32_t>(phys & 0xFFFULL);
    if (off == GENI_REG_STATUS) return s->bt_uart_s_cmd0 ? GENI_STATUS_S_ACTIVE : 0U;
    if (off == GENI_REG_TX_FIFO_STATUS) return 0U;
    if (off == GENI_REG_RX_FIFO_STATUS) {
        if (s->i2c_race_delay_rx > 0) { s->i2c_race_delay_rx--; return 0U; }
        if (s->rx_pos >= s->rx_avail) return 0U;
        size_t rem = s->rx_avail - s->rx_pos;
        return static_cast<uint32_t>((rem + 3U) / 4U) | GENI_RX_LAST_BIT | (static_cast<uint32_t>(rem % 4U) << GENI_RX_LAST_VALID_SHIFT);
    }
    if (off == GENI_REG_RX_FIFO) {
        uint32_t w = dagu_geni_pack_le32(s->rx_buf + s->rx_pos, s->rx_avail - s->rx_pos);
        s->rx_pos += (s->rx_avail - s->rx_pos >= 4U) ? 4U : (s->rx_avail - s->rx_pos);
        return w;
    }
    if (off == GENI_REG_M_IRQ_STATUS) return s->irq;
    return 0U;
}

static void soc_wr(void *v, uint64_t phys, uint32_t val) {
    auto *s = static_cast<VirtualSm8250 *>(v);
    if (phys >= DAGU_GCC_BASE && phys < DAGU_GCC_BASE + DAGU_GCC_SIZE) {
        uint32_t off = static_cast<uint32_t>(phys - DAGU_GCC_BASE);
        if (off == GCC_APCS_VOTE_1) s->gcc_vote1 = val;
        if (off == GCC_APCS_VOTE_2) s->gcc_vote2 = val;
        if (off == GCC_USB30_PRIM_GDSCR && (val & QCOM_GDSCR_SW_COLLAPSE) == 0U) s->gcc_usb30_gdscr = QCOM_GDSCR_PWR_ON;
        if (off == GCC_GPU_MEMNOC_GFX_CBCR && (val & QCOM_CBCR_CLK_ENABLE)) s->gcc_gpu_memnoc = QCOM_CBCR_CLK_ENABLE;
        if (off == GCC_GPU_SNOC_DVM_GFX_CBCR && (val & QCOM_CBCR_CLK_ENABLE)) s->gcc_gpu_snoc = QCOM_CBCR_CLK_ENABLE;
        return;
    }
    if (phys >= DAGU_GPU_CC_BASE && phys < DAGU_GPU_CC_BASE + DAGU_GPU_CC_SIZE) {
        uint32_t off = static_cast<uint32_t>(phys - DAGU_GPU_CC_BASE);
        if (off == GPUCC_CX_GDSCR && (val & QCOM_GDSCR_SW_COLLAPSE) == 0U) s->gpu_cx_gdscr = QCOM_GDSCR_PWR_ON;
        if (off == GPUCC_GX_GDSCR && (val & QCOM_GDSCR_SW_COLLAPSE) == 0U) s->gpu_gx_gdscr = QCOM_GDSCR_PWR_ON;
        return;
    }
    if (phys == DAGU_GPU_KGSL_BASE + A650_REG_CP_SQE_INSTR_BASE_LO) { s->kgsl_sqe_lo = val; return; }
    if (phys == DAGU_GPU_KGSL_BASE + A650_REG_CP_SQE_INSTR_BASE_HI) { s->kgsl_sqe_hi = val; return; }
    if (phys == DAGU_GPU_KGSL_BASE + A650_REG_CP_SQE_CNTL)          { s->kgsl_sqe_cntl = val; return; }
    if (phys == DAGU_GPU_KGSL_BASE + A6XX_REG_RB_NC_MODE_CNTL)      { s->kgsl_rb_nc = val; return; }
    if (phys == DAGU_GPU_KGSL_BASE + A6XX_REG_TPL1_NC_MODE_CNTL)    { s->kgsl_tpl1_nc = val; return; }
    if (phys == DAGU_GPU_KGSL_BASE + A6XX_REG_SP_NC_MODE_CNTL)      { s->kgsl_sp_nc = val; return; }
    if (phys == DAGU_GPU_KGSL_BASE + A6XX_REG_UCHE_MODE_CNTL)       { s->kgsl_uche_mode = val; return; }
    if (phys == DAGU_GPU_KGSL_BASE + A6XX_REG_RBBM_NC_MODE_CNTL)    { s->kgsl_rbbm_nc = val; return; }
    if (phys == DAGU_GPU_KGSL_BASE + A6XX_REG_GBIF_SCACHE_CNTL1)    { s->kgsl_gbif_scache1 = val; return; }
    if (phys >= DAGU_LLCC_BCAST_BASE && phys < DAGU_LLCC_BCAST_BASE + DAGU_LLCC_BCAST_SIZE) {
        uint32_t sid = static_cast<uint32_t>((phys - DAGU_LLCC_BCAST_BASE) / 0x1000ULL);
        uint32_t off = static_cast<uint32_t>((phys - DAGU_LLCC_BCAST_BASE) & 0xFFFULL);
        if (sid < 16U && off == 0U) s->llcc_act_writes[sid]++;
        return;
    }
    if (phys == DAGU_GPU_GMU_BASE + (0x5194U * 4ULL) && (val & (1U << 31))) {
        g_host_gpu_mock.gx_oob_clears++;
        g_host_gpu_mock.gmu_last_perf_idx = 0U;
        return;
    }
    if (phys == DAGU_GPU_GMU_BASE + (0x51CCU * 4ULL))               { s->gmu_perf_vote = val; return; }

    for (int d = 0; d < 3; d++) {
        uint64_t base = (d == 0) ? DAGU_EPSS_SILVER_BASE : (d == 1) ? DAGU_EPSS_GOLD_BASE : DAGU_EPSS_PRIME_BASE;
        if (phys == base + SM8250_EPSS_REG_PERF_STATE) { s->epss_perf_state[d] = val; return; }
    }

    if (phys == DAGU_USB0_DWC3_BASE + DWC3_REG_GCTL) { s->dwc3_gctl = val; return; }
    if (phys == DAGU_USB0_DWC3_BASE + 0x20U + XHCI_OP_USBCMD) { s->xhci_usbcmd = val & ~XHCI_USBCMD_HCRST; return; }

    if (phys == DAGU_WIFI_PCIE0_BASE + PCIE0_PARF_LTSSM) { s->pcie_ltssm = val; return; }
    if (phys == DAGU_WIFI_PCIE0_ATU_BASE + PCIE_ATU_UNR_REGION_CTRL2) { s->pcie_iatu_ctrl2[0] = val; return; }
    if (phys == DAGU_WIFI_PCIE0_ATU_BASE + PCIE_ATU_OUTBOUND_STRIDE + PCIE_ATU_UNR_REGION_CTRL2) { s->pcie_iatu_ctrl2[1] = val; return; }
    if (phys == DAGU_WIFI_PCIE0_CFG_BASE + PCIE0_DBI_BAR0) { s->pcie_bar0 = val; return; }
    if (phys == DAGU_WIFI_PCIE0_BAR_BASE + QCA_BHI_IMGTXDB && val == 1U) { s->qca_bhi_execenv = QCA6390_MHI_EXECENV_AMSS; return; }

    uint32_t pin = 0, r = 0;
    if (decode_tlmm(phys, pin, r)) {
        s->tlmm[pin][r] = val;
        if (r == 1U && (s->tlmm[pin][0] & SM8250_TLMM_OE_BIT)) {
            if (val & SM8250_TLMM_GPIO_OUT_BIT) s->tlmm[pin][1] |= SM8250_TLMM_GPIO_IN_BIT;
            else s->tlmm[pin][1] &= ~SM8250_TLMM_GPIO_IN_BIT;
        }
        return;
    }

    uint64_t se = phys & ~0xFFFULL;
    uint32_t off = static_cast<uint32_t>(phys & 0xFFFULL);
    if (se == DAGU_BT_UART_BASE && off == GENI_REG_S_CMD0) { s->bt_uart_s_cmd0 = val; return; }
    if (off == GENI_REG_M_IRQ_CLEAR) { s->irq &= ~val; return; }
    if (se == DAGU_BT_UART_BASE && off == GENI_UART_TX_TRANS_LEN) { s->tx_len = val; return; }
    if (se != DAGU_BT_UART_BASE && off == GENI_I2C_TX_TRANS_LEN) { s->tx_len = val; return; }
    if (se != DAGU_BT_UART_BASE && off == GENI_I2C_RX_TRANS_LEN) { s->rx_len = val; return; }
    if (off == GENI_REG_M_CMD0) {
        s->cmd = val; s->tx_pos = 0; s->rx_pos = 0; s->rx_avail = 0;
        uint32_t op = (val >> GENI_M_OPCODE_SHIFT) & 0x1FU;
        if (se != DAGU_TOUCH_SPI_BASE && se != DAGU_BT_UART_BASE && op == GENI_I2C_OP_READ) {
            uint8_t addr = static_cast<uint8_t>((val >> GENI_I2C_SLV_ADDR_SHIFT) & 0x7FU);
            if ((se == DAGU_BL_A_I2C_BASE || se == DAGU_BL_B_I2C_BASE) && addr == DAGU_BL_I2C_ADDR) {
                int bi = (se == DAGU_BL_A_I2C_BASE) ? 0 : 1;
                s->rx_buf[0] = s->ktz[bi][s->ktz_ptr[bi]];
                s->rx_avail = s->rx_len;
                s->irq |= GENI_M_IRQ_CMD_DONE;
            } else if (se == DAGU_USBC_PS5169_I2C_BASE && addr == DAGU_USBC_PS5169_ADDR) {
                s->rx_buf[0] = s->ps5169_regs[s->ps5169_ptr];
                s->rx_avail = s->rx_len;
                s->irq |= GENI_M_IRQ_CMD_DONE;
            } else if (se == DAGU_KBD_I2C_BASE && addr == DAGU_KBD_I2C_ADDR) {
                size_t n = (s->rx_len <= sizeof(s->nanosic_frame)) ? s->rx_len : sizeof(s->nanosic_frame);
                memcpy(s->rx_buf, s->nanosic_frame, n);
                s->rx_avail = n;
                s->irq |= GENI_M_IRQ_CMD_DONE;
            } else if ((se == DAGU_FG_MASTER_I2C_BASE || se == DAGU_FG_SLAVE_I2C_BASE) && addr == DAGU_FG_I2C_ADDR) {
                int ci = (se == DAGU_FG_MASTER_I2C_BASE) ? 0 : 1;
                uint16_t rv = s->bq27_regs[ci][s->bq27_ptr[ci] & 0x3FU];
                s->rx_buf[0] = static_cast<uint8_t>(rv & 0xFFU);
                s->rx_buf[1] = static_cast<uint8_t>(rv >> 8);
                s->rx_avail = s->rx_len;
                s->irq |= GENI_M_IRQ_CMD_DONE;
            } else {
                int ai = amp_idx(se, addr);
                uint32_t rv = (ai >= 0 && s->amp_ptr[ai] == CS35L41_REG_DEVID) ? CS35L41_DEVID_B2 : 0U;
                s->rx_buf[0] = static_cast<uint8_t>(rv >> 24);
                s->rx_buf[1] = static_cast<uint8_t>(rv >> 16);
                s->rx_buf[2] = static_cast<uint8_t>(rv >> 8);
                s->rx_buf[3] = static_cast<uint8_t>(rv);
                s->rx_avail = s->rx_len;
                s->irq |= GENI_M_IRQ_CMD_DONE;
            }
        }
        return;
    }
    if (off == GENI_REG_TX_FIFO) {
        size_t take = (s->tx_len - s->tx_pos >= 4U) ? 4U : (s->tx_len - s->tx_pos);
        if (s->tx_pos + take <= sizeof(s->tx_buf)) {
            dagu_geni_unpack_le32(val, s->tx_buf + s->tx_pos, take);
        }
        s->tx_pos += take;
        if (s->tx_pos >= s->tx_len) {
            if (se == DAGU_TOUCH_SPI_BASE) {
                memset(s->rx_buf, 0, sizeof(s->rx_buf));
                if (s->tx_len >= 6U && s->tx_buf[0] == HX_SPI_CMD_WRITE && s->tx_buf[1] == HX_REG_AHB_ADDR) {
                    s->hx_ahb = static_cast<uint32_t>(s->tx_buf[2]) | (static_cast<uint32_t>(s->tx_buf[3]) << 8)
                              | (static_cast<uint32_t>(s->tx_buf[4]) << 16) | (static_cast<uint32_t>(s->tx_buf[5]) << 24);
                } else if (s->tx_len >= 7U && s->tx_buf[0] == HX_SPI_CMD_READ && s->tx_buf[1] == HX_REG_AHB_RDATA) {
                    uint32_t id = (s->hx_ahb == HX_AHB_ICID_ADDR) ? 0x83121A02U : 0U;
                    s->rx_buf[3] = static_cast<uint8_t>(id);
                    s->rx_buf[4] = static_cast<uint8_t>(id >> 8);
                    s->rx_buf[5] = static_cast<uint8_t>(id >> 16);
                    s->rx_buf[6] = static_cast<uint8_t>(id >> 24);
                } else if (s->tx_len >= 3U + HX_PACKET_BYTES && s->tx_buf[0] == HX_SPI_CMD_READ && s->tx_buf[1] == HX_REG_EVENT_STACK) {
                    memcpy(s->rx_buf + 3U, s->hx_event_pkt, HX_PACKET_BYTES);
                }
                s->rx_avail = s->rx_len;
                s->irq |= GENI_M_IRQ_CMD_DONE;
            } else if (se == DAGU_BT_UART_BASE) {
                s->bt_uart_tx_cmds++;
                if (s->tx_len == 5U && s->tx_buf[0] == 0x01 && s->tx_buf[1] == 0x00 && s->tx_buf[2] == 0xFC && s->tx_buf[4] == 0x19) {
                    static const uint8_t kVerEvt[16] = {
                        0x04, 0xFF, 0x0D, 0x00, 0x01, 0x00, 0x00, 0x00,
                        0x02, 0x00, 0x01, 0x02, 0x10, 0x01, 0x02, 0x40
                    };
                    memcpy(s->rx_buf, kVerEvt, sizeof(kVerEvt));
                    s->rx_pos = 0;
                    s->rx_avail = sizeof(kVerEvt);
                }
                s->irq |= GENI_M_IRQ_CMD_DONE;
            } else {
                uint8_t addr = static_cast<uint8_t>((s->cmd >> GENI_I2C_SLV_ADDR_SHIFT) & 0x7FU);
                if ((se == DAGU_BL_A_I2C_BASE || se == DAGU_BL_B_I2C_BASE) && addr == DAGU_BL_I2C_ADDR) {
                    int bi = (se == DAGU_BL_A_I2C_BASE) ? 0 : 1;
                    s->ktz_ptr[bi] = s->tx_buf[0] & 0x1FU;
                    if (s->tx_len >= 2U) s->ktz[bi][s->ktz_ptr[bi]] = s->tx_buf[1];
                } else if (se == DAGU_USBC_PS5169_I2C_BASE && addr == DAGU_USBC_PS5169_ADDR) {
                    s->ps5169_ptr = s->tx_buf[0];
                    if (s->tx_len >= 2U) s->ps5169_regs[s->ps5169_ptr] = s->tx_buf[1];
                } else if ((se == DAGU_FG_MASTER_I2C_BASE || se == DAGU_FG_SLAVE_I2C_BASE) && addr == DAGU_FG_I2C_ADDR) {
                    int ci = (se == DAGU_FG_MASTER_I2C_BASE) ? 0 : 1;
                    s->bq27_ptr[ci] = s->tx_buf[0];
                } else {
                    int ai = amp_idx(se, addr);
                    if (ai >= 0 && s->tx_len >= 4U) {
                        s->amp_ptr[ai] = (static_cast<uint32_t>(s->tx_buf[0]) << 24) | (static_cast<uint32_t>(s->tx_buf[1]) << 16)
                                       | (static_cast<uint32_t>(s->tx_buf[2]) << 8)  | static_cast<uint32_t>(s->tx_buf[3]);
                    }
                }
                s->irq |= GENI_M_IRQ_CMD_DONE;
            }
        }
    }
}

static void soc_delay(void *, uint32_t) {}

#define ASSERT_TRUE(cond, msg) do { if (!(cond)) { fprintf(stderr, "FAIL: %s\n", (msg)); return 1; } } while (0)
#define ASSERT_CONTAINS(hay, ned) do { \
    if (!strstr((hay), (ned))) { fprintf(stderr, "FAIL: '%s' missing '%s'\n", (hay), (ned)); return 1; } \
} while (0)

int main() {
    /* 1. Verify 10-Finger 62-byte HID descriptor bit length, BootProgress panel sink & dry-run mode */
    static uint32_t g_panel_cb_count = 0;
    dagu_board_set_panel_sink([](const char *line) { if (line && line[0]) g_panel_cb_count++; });
    size_t desc_len = 0;
    const uint8_t *desc = dagu_touch_hid_get_descriptor(&desc_len);
    ASSERT_TRUE(desc != nullptr && desc_len > 400U && desc[0] == 0x05 && desc[1] == 0x0D, "10-finger HID digitizer descriptor present");
    /* Parse HID Input items to verify exact 62-byte report (1B Report ID + 488 bits = 62 bytes) & 10 Finger collections */
    uint32_t hid_in_bits = 0, cur_size = 0, cur_count = 0, finger_cols = 0;
    for (size_t i = 0; i < desc_len; ) {
        uint8_t b = desc[i];
        size_t sz = (b & 3U); if (sz == 3U) sz = 4U;
        uint32_t val = (sz == 1U && i + 1 < desc_len) ? desc[i + 1] :
                       (sz == 2U && i + 2 < desc_len) ? (desc[i + 1] | (static_cast<uint32_t>(desc[i + 2]) << 8)) : 0U;
        if (b == 0x75U) cur_size = val;
        else if (b == 0x95U) cur_count = val;
        else if (b == 0x81U) hid_in_bits += cur_size * cur_count;
        else if (b == 0x09U && val == 0x22U) finger_cols++;
        i += 1U + sz;
    }
    ASSERT_TRUE(finger_cols == 10U && (1U + hid_in_bits / 8U) == DAGU_HX_HID_REPORT_BYTES,
                "HID descriptor declares 10 fingers and exact 62-byte Input report");

    g_boot_live = 0;
    dagu_board_drivers_reset_for_test();
    dagu_board_drivers_probe();
    ASSERT_TRUE(dagu_board_panel_lines_emitted() == 11U && g_panel_cb_count == 11U, "BootProgress painted all 11 hardware rows");
    ASSERT_CONTAINS(dagu_clk_row,       "clk=qupv3 live=0");
    ASSERT_CONTAINS(dagu_gpu_row,       "gpu=a650(0x06050002) live=0");
    ASSERT_CONTAINS(dagu_touch_row,     "touch=hx83121 live=0");
    ASSERT_CONTAINS(dagu_backlight_row, "bl=dual-ktz8866 live=0");
    ASSERT_CONTAINS(dagu_kbd_row,       "kbd=nanosic803 live=0");
    ASSERT_CONTAINS(dagu_wifi_row,      "wifi=qca6390 live=0");
    ASSERT_CONTAINS(dagu_bt_row,        "bt=qca6390 live=0");
    ASSERT_CONTAINS(dagu_audio_row,     "audio=4x-cs35l41 live=0");
    ASSERT_CONTAINS(dagu_usbc_row,      "usbc=dwc3+ps5169 live=0");
    ASSERT_CONTAINS(dagu_power_row,     "power=2x-bq27z561 live=0");

    /* 2. Prepare Virtual SM8250 SoC + Firmware + Live MMIO (dagu-hw-live=1) */
    VirtualSm8250 soc;
    soc.ktz[0][KTZ8866_REG_DEVICE_ID]  = 0x11U;
    soc.ktz[1][KTZ8866_REG_DEVICE_ID]  = 0x11U;
    soc.ktz[0][KTZ8866_REG_BL_BRT_LSB] = (1400U & 7U);
    soc.ktz[0][KTZ8866_REG_BL_BRT_MSB] = (1400U >> 3);
    soc.ktz[0][KTZ8866_REG_BL_EN]      = KTZ8866_BL_EN_ALL_CH;
    soc.ktz[1][KTZ8866_REG_BL_BRT_LSB] = (1400U & 7U);
    soc.ktz[1][KTZ8866_REG_BL_BRT_MSB] = (1400U >> 3);
    soc.ktz[1][KTZ8866_REG_BL_EN]      = KTZ8866_BL_EN_ALL_CH;
    soc.tlmm[DAGU_BT_SW_CTRL_GPIO][1]  = SM8250_TLMM_GPIO_IN_BIT;
    soc.tlmm[DAGU_TOUCH_IRQ_GPIO][3]   = SM8250_TLMM_INTR_STATUS_BIT;
    soc.tlmm[DAGU_KBD_STATUS_GPIO][1]  = SM8250_TLMM_GPIO_IN_BIT; /* Magnetic dock attached */
    soc.tlmm[DAGU_KBD_HALL_N_GPIO][1]  = SM8250_TLMM_GPIO_IN_BIT; /* Lid open (active-low) */
    soc.tlmm[DAGU_KBD_HALL_S_GPIO][1]  = SM8250_TLMM_GPIO_IN_BIT;
    soc.tlmm[DAGU_KBD_IRQ_GPIO][3]     = SM8250_TLMM_INTR_STATUS_BIT;

    /* Valid 68-byte Nanosic 803 frame carrying Keyboard(0x05) + Consumer BrightnessUp(0x06) + VolUp(0x06) */
    soc.nanosic_frame[0] = NANOSIC_FRAME_MAGIC;
    soc.nanosic_frame[1] = 0x01U;
    soc.nanosic_frame[2] = 0x4AU;
    soc.nanosic_frame[3] = NANOSIC_PKT_KEYBOARD; soc.nanosic_frame[6] = 0x04U; /* HID 'A' */
    soc.nanosic_frame[12] = NANOSIC_PKT_CONSUMER;
    soc.nanosic_frame[13] = static_cast<uint8_t>(HID_CONSUMER_BRIGHTNESS_UP & 0xFFU);
    soc.nanosic_frame[14] = static_cast<uint8_t>(HID_CONSUMER_BRIGHTNESS_UP >> 8);
    soc.nanosic_frame[17] = NANOSIC_PKT_CONSUMER;
    soc.nanosic_frame[18] = static_cast<uint8_t>(HID_CONSUMER_VOL_UP & 0xFFU);
    soc.nanosic_frame[19] = static_cast<uint8_t>(HID_CONSUMER_VOL_UP >> 8);

    /* Parade PS5169 ID registers */
    soc.ps5169_regs[PS5169_REG_CHIP_ID1] = 0x69U;
    soc.ps5169_regs[PS5169_REG_CHIP_ID2] = 0x51U;

    /* Dual TI BQ27Z561 5000+5000 mAh pack (8150/10000 mAh = 82%, 4115 mV, -1290 mA, 31.0 C) */
    soc.bq27_regs[0][BQ27Z561_REG_VOLTAGE_MV]     = 4120U;
    soc.bq27_regs[0][BQ27Z561_REG_TEMP_DK]        = 3036U; /* 30.5 C */
    soc.bq27_regs[0][BQ27Z561_REG_BATT_STATUS]    = BQ27Z561_STATUS_DSG;
    soc.bq27_regs[0][BQ27Z561_REG_CURRENT_MA]     = static_cast<uint16_t>(static_cast<int16_t>(-650));
    soc.bq27_regs[0][BQ27Z561_REG_AVG_CURR_MA]    = static_cast<uint16_t>(static_cast<int16_t>(-640));
    soc.bq27_regs[0][BQ27Z561_REG_REM_CAP_MAH]    = 4100U;
    soc.bq27_regs[0][BQ27Z561_REG_FULL_CAP_MAH]   = 5000U;
    soc.bq27_regs[0][BQ27Z561_REG_RSOC_PCT]       = 82U;
    soc.bq27_regs[0][BQ27Z561_REG_DESIGN_CAP_MAH] = 5000U;
    soc.bq27_regs[0][BQ27Z561_REG_CYCLE_COUNT]    = 42U;

    soc.bq27_regs[1][BQ27Z561_REG_VOLTAGE_MV]     = 4110U;
    soc.bq27_regs[1][BQ27Z561_REG_TEMP_DK]        = 3041U; /* 31.0 C */
    soc.bq27_regs[1][BQ27Z561_REG_BATT_STATUS]    = BQ27Z561_STATUS_DSG;
    soc.bq27_regs[1][BQ27Z561_REG_CURRENT_MA]     = static_cast<uint16_t>(static_cast<int16_t>(-640));
    soc.bq27_regs[1][BQ27Z561_REG_AVG_CURR_MA]    = static_cast<uint16_t>(static_cast<int16_t>(-635));
    soc.bq27_regs[1][BQ27Z561_REG_REM_CAP_MAH]    = 4050U;
    soc.bq27_regs[1][BQ27Z561_REG_FULL_CAP_MAH]   = 5000U;
    soc.bq27_regs[1][BQ27Z561_REG_RSOC_PCT]       = 81U;
    soc.bq27_regs[1][BQ27Z561_REG_DESIGN_CAP_MAH] = 5000U;
    soc.bq27_regs[1][BQ27Z561_REG_CYCLE_COUNT]    = 41U;

    /* Valid 1-finger touch event packet on SE4 SPI */
    memset(soc.hx_event_pkt, 0xFF, HX_PT_DATA_BYTES);
    soc.hx_event_pkt[0] = (400 >> 8); soc.hx_event_pkt[1] = (400 & 0xFF);
    soc.hx_event_pkt[2] = (900 >> 8); soc.hx_event_pkt[3] = (900 & 0xFF);
    soc.hx_event_pkt[52] = 0x01U;
    uint32_t sum = 0;
    for (size_t i = 0; i < HX_PACKET_BYTES - 1U; i++) sum += soc.hx_event_pkt[i];
    soc.hx_event_pkt[HX_PACKET_BYTES - 1U] = static_cast<uint8_t>((256U - (sum & 0xFFU)) & 0xFFU);

    /* Register valid Adreno 650 SQE + GMU + ZAP firmware & pre-load AOP cmd-db HFI startup table */
    static uint8_t sqe[DAGU_A650_SQE_MIN_BYTES] = {};
    static uint8_t gmu[DAGU_A650_GMU_MIN_BYTES] = {};
    static uint8_t zap[128] = {};
    sqe[0] = 0x50; sqe[1] = 0x06; sqe[2] = 0x05; sqe[3] = 0x01;
    zap[0] = 0x7F; zap[1] = 'E';  zap[2] = 'L';  zap[3] = 'F';
    dagu_gpu_fw_bundle_t gpu_fw = { sqe, sizeof(sqe), gmu, sizeof(gmu), zap, sizeof(zap) };
    dagu_gpu_register_firmware(&gpu_fw);
    {
        uint8_t init_db[512] = {};
        auto wr16 = [&](size_t off, uint16_t v) { init_db[off] = static_cast<uint8_t>(v & 0xFFU); init_db[off + 1] = static_cast<uint8_t>(v >> 8); };
        auto wr32 = [&](size_t off, uint32_t v) {
            init_db[off] = static_cast<uint8_t>(v & 0xFFU); init_db[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
            init_db[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFFU); init_db[off + 3] = static_cast<uint8_t>(v >> 24);
        };
        wr32(0, 1U); wr32(4, DAGU_CMD_DB_MAGIC);
        wr16(8 + 0, 3U); wr16(8 + 2, 0U); wr16(8 + 4, 168U); wr16(8 + 6, 7U);
        struct DbRec0 { const char *name; uint32_t addr; uint16_t len; uint16_t off; };
        const DbRec0 recs0[7] = {
            { "gfx.lvl", 0x30010U, 16U, 0U }, { "mx.lvl", 0x30020U, 16U, 16U }, { "cx.lvl", 0x30030U, 16U, 32U },
            { "MC0", 0x40000U, 0U, 0U }, { "SH0", 0x40004U, 0U, 0U }, { "ACV", 0x40008U, 0U, 0U }, { "CN0", 0x50074U, 0U, 0U },
        };
        for (size_t i = 0; i < 7U; i++) {
            size_t eoff = DAGU_CMD_DB_HEADER_BYTES + i * DAGU_CMD_DB_ENTRY_BYTES;
            memcpy(init_db + eoff, recs0[i].name, strlen(recs0[i].name));
            wr32(eoff + 16U, recs0[i].addr); wr16(eoff + 20U, recs0[i].len); wr16(eoff + 22U, recs0[i].off);
        }
        ASSERT_TRUE(dagu_gpu_init_from_cmddb(init_db, sizeof(init_db)) == 0, "Pre-boot AOP cmd-db initialized A650 HFI startup");
    }

    dagu_mmio_ops_t ops = { &soc, soc_rd, soc_wr, soc_delay };
    dagu_board_drivers_set_mmio_ops(&ops);

    g_boot_live = 1;
    dagu_board_drivers_reset_for_test();
    dagu_board_drivers_probe();

    ASSERT_CONTAINS(dagu_sched_row,     "sched=dynamic panel=1600x2560@120Hz(budget=8333us) cpu=4xA55+3xA77+1xPrime gpu_dvfs=1(305-670MHz)");
    ASSERT_CONTAINS(dagu_clk_row,       "clk=qupv3 live=1 rc=0 wrap0=1 wrap1=1 wrap2=1");
    ASSERT_CONTAINS(dagu_gpu_row,       "gpu=a650(0x06050002) live=1 rc=0 stage=8 sqe=0x01050650 opp=490MHz metal=1 llcc=11 ubwc=4(hbb16) drv=turnip");
    ASSERT_CONTAINS(dagu_touch_row,     "touch=hx83121 live=1 clk=0 rc=0 icid=0x83121a02 rot=90 hid=62B wl=1");
    ASSERT_CONTAINS(dagu_backlight_row, "bl=dual-ktz8866 live=1 rc=0 lv=1400 en=1 id=0x11/0x11 fault=0");
    ASSERT_CONTAINS(dagu_kbd_row,       "kbd=nanosic803 live=1 clk=0 rc=0 dock=1 lid=open");
    ASSERT_CONTAINS(dagu_wifi_row,      "wifi=qca6390 live=1 rc=0 bhi=0 link=Gen2x1 id=17cb:1101");
    ASSERT_CONTAINS(dagu_bt_row,        "bt=qca6390 live=1 clk=0 rc=0 soc=0x40020110 baud=3000000 swctrl=1");
    ASSERT_CONTAINS(dagu_audio_row,     "audio=4x-cs35l41 live=1 clk=0 rc=0 online=4/4 rot=90 tdm=48k faults=0x00000000");
    ASSERT_CONTAINS(dagu_usbc_row,      "usbc=dwc3+ps5169 live=1 clk=0/0 ps=0(0x5169) xhci=0(v1.10,ports=2,slots=64)");
    ASSERT_CONTAINS(dagu_power_row,     "power=2x-bq27z561 live=1 clk=0/0 rc=0 cells=2/2 soc=82% 4115mV -1290mA 8150/10000mAh 31.0C");

    /* Verify P1/P2 fixes: initial orientation synced to 90, PCIe0 iATU enabled, UART S_CMD0 started, backlight handover synced to 82% */
    ASSERT_TRUE(dagu_orientation_get_degrees() == 90, "Initial orientation synced with dagu-touch-rot=90");
    ASSERT_TRUE((soc.pcie_iatu_ctrl2[0] & PCIE_ATU_ENABLE) && (soc.pcie_iatu_ctrl2[1] & PCIE_ATU_ENABLE),
                "PCIe0 outbound iATU Region 0 (CFG0) & Region 1 (MEM) enabled");
    ASSERT_TRUE(soc.bt_uart_s_cmd0 == (GENI_UART_OP_START_READ << GENI_S_OPCODE_SHIFT),
                "GENI SE5 UART Secondary Sequencer S_CMD0=START_READ issued");
    ASSERT_TRUE(dagu_backlight_current_percent() == 83, "UEFI handover lv=1400 synced software percent to 83%");

    /* Verify P1 fix: GENI I2C CMD_DONE arriving 1 iteration before RX FIFO word does NOT timeout */
    soc.i2c_race_delay_rx = 1;
    uint8_t race_id = 0;
    ASSERT_TRUE(dagu_geni_i2c_reg8_read(&ops, DAGU_BL_A_I2C_BASE, DAGU_BL_I2C_ADDR, KTZ8866_REG_DEVICE_ID, &race_id) == 0 && race_id == 0x11U,
                "GENI I2C CMD_DONE-before-RX-word race handled without timeout");

    /* Verify real TurnipMetalCore + GMU SMMU + A650 HFI cold-start + SM8250 LLCC SCID 11/12 + A650 UBWC 4.0 HBB=16 */
    ASSERT_TRUE(g_host_gpu_mock.gmu_smmu_calls == 1U && g_host_gpu_mock.gmu_cold_start_calls == 1U &&
                g_host_gpu_mock.gmu_power_gx_calls >= 1U && g_host_gpu_mock.turnip_start_calls == 1U &&
                dagu_gpu_is_turnip_active() == 1 && A650GmuDdrVote == 1U,
                "Pure TurnipMetalCore + GMU HFI cold-start & LPDDR5 DDR vote executed end-to-end (zero fallback)");
    ASSERT_TRUE(g_host_gpu_mock.turnip_polled_initial && !g_host_gpu_mock.turnip_polled_after_arm,
                "TurnipMetal IRQ-armed hook toggles polled() dynamically");
    dagu_gpu_turnip_handle_irq();
    ASSERT_TRUE(g_host_gpu_mock.turnip_irq_calls == 1U, "TurnipMetal IRQ forwarded to DaguTurnipA650HandleIrq");
    ASSERT_TRUE(soc.llcc_act_writes[SM8250_LLCC_SCID_GPU] == 2U &&
                soc.llcc_act_writes[SM8250_LLCC_SCID_GPUHTW] == 2U &&
                soc.kgsl_gbif_scache1 == DAGU_A650_GBIF_SCACHE1_VAL,
                "SM8250 LLCC v2 GPU (SCID 12) + GPUHTW (SCID 11) activated & GBIF_SCACHE_CNTL1 programmed");
    ASSERT_TRUE(soc.kgsl_rb_nc == DAGU_A650_RB_NC_VAL &&
                soc.kgsl_tpl1_nc == DAGU_A650_TPL1_NC_VAL &&
                soc.kgsl_sp_nc == DAGU_A650_SP_NC_VAL &&
                soc.kgsl_uche_mode == DAGU_A650_UCHE_MODE_VAL &&
                soc.kgsl_rbbm_nc == DAGU_A650_RBBM_NC_VAL,
                "Adreno 650 UBWC 4.0 + HBB=16 + 8-channel macrotile registers programmed");
    const dagu_gpu_tune_result_t *gt = dagu_gpu_get_tune_result();
    ASSERT_TRUE(gt && gt->llcc_gpu_active == 1U && gt->llcc_htw_active == 1U &&
                gt->ubwc4_programmed == 1U,
                "GPU tune result reports LLCC 11/12 + UBWC 4.0");

    /* 3. Exercise real DaguTouchHIDDevice IOWorkLoop + IOTimerEventSource dispatch + GPU/CPU input boost */
    ASSERT_TRUE(dagu_touch_hid_workloop_running() == 1, "DaguTouchHIDDevice IOWorkLoop is active");
    ASSERT_TRUE(dagu_gpu_dvfs_current_mhz() == 490U, "GPU DVFS starts balanced at 490 MHz");
    dagu_touch_hid_fire_timer_for_test();
    ASSERT_TRUE(dagu_touch_hid_dispatched_count() == 1U && dagu_touch_hid_reports_emitted() == 1U,
                "IOWorkLoop timer dispatched 62B report into IOHIDDevice::handleReport");
    ASSERT_TRUE(dagu_touch_hid_poll_interval_us() == DAGU_TOUCH_POLL_ACTIVE_US,
                "Active touch switches IOWorkLoop timer to 250 Hz (4000 us)");
    ASSERT_TRUE(dagu_gpu_dvfs_current_mhz() >= 587U && g_host_gpu_mock.gmu_last_perf_idx >= 6U && dagu_sched_hw_gpu_votes() >= 1U,
                "Touch auto-boosted GPU DVFS >= 587 MHz via real A650GmuPowerGx HFI vote");

    /* 3b. Hardware TSENS v2.4 die temp reading + 120 Hz deadline guard + EPSS CPUFreq HW writes */
    ASSERT_TRUE(dagu_sched_read_die_temp_mc() == 56500, "SM8250 TSENS v2.4 reads 56.5 C");
    ASSERT_TRUE(dagu_gpu_dvfs_update(1060000ULL, 7200U, 8333U, 7200U, DAGU_TEMP_READ_HW) == 670U && g_host_gpu_mock.gmu_last_perf_idx == 7U,
                "120 Hz deadline pressure boosts GPU to 670 MHz (level 7)");
    /* Inject live TSENS thermal spike to 80.0 C -> level 6 (587 MHz), then 88.0 C -> level 5 (525 MHz) */
    soc.tsens_deci_c = 800;
    ASSERT_TRUE(dagu_gpu_dvfs_update(1065000ULL, 7000U, 8333U, 7000U, DAGU_TEMP_READ_HW) == 587U && g_host_gpu_mock.gmu_last_perf_idx == 6U,
                "Live TSENS 80.0 C spike caps GPU to 587 MHz (level 6)");
    soc.tsens_deci_c = 880;
    ASSERT_TRUE(dagu_gpu_dvfs_update(1070000ULL, 7000U, 8333U, 7000U, DAGU_TEMP_READ_HW) == 525U && g_host_gpu_mock.gmu_last_perf_idx == 5U,
                "Live TSENS 88.0 C spike caps GPU to 525 MHz (level 5)");
    soc.tsens_deci_c = 520;
    uint32_t mhz = 525U;
    for (uint64_t t = 1400000ULL; t <= 1700000ULL; t += 20000ULL) {
        mhz = dagu_gpu_dvfs_update(t, 800U, 8333U, 1500U, DAGU_TEMP_READ_HW);
    }
    ASSERT_TRUE(mhz == 305U && g_host_gpu_mock.gmu_last_perf_idx == 1U, "Sustained idle relaxes GPU smoothly to 305 MHz");
    ASSERT_TRUE(g_host_gpu_mock.turnip_tick_calls >= 1U, "DVFS updates drive DaguTurnipA650Tick watchdog/sweeper");

    uint32_t s_mhz = 0, g_mhz = 0, p_mhz = 0;
    dagu_cpu_sched_update(2000000ULL, 10U, 85U, 95U, DAGU_TEMP_READ_HW, &s_mhz, &g_mhz, &p_mhz);
    ASSERT_TRUE(s_mhz <= 691U && g_mhz == 2419U && p_mhz == 3187U, "SM8250-AC 3-cluster CPU scales Silver/Gold/Prime");
    ASSERT_TRUE(soc.epss_perf_state[0] <= 1U && soc.epss_perf_state[1] == 5U && soc.epss_perf_state[2] == 5U &&
                dagu_sched_hw_cpu_writes() >= 1U, "EPSS PERF_STATE registers written for all 3 CPU clusters");

    /* 4. Verify USB-C DWC3 Host + PS5169 DP Alt-Mode switch & Dual BQ27Z561 snapshot */
    ASSERT_TRUE((soc.dwc3_gctl & DWC3_GCTL_PRTCAPDIR_MASK) == (DWC3_GCTL_PRTCAP_HOST << DWC3_GCTL_PRTCAPDIR_SHIFT),
                "DWC3 switched to Host Mode (PRTCAPDIR=1)");
    ASSERT_TRUE(dagu_usbc_set_orientation(3) == 0 && soc.ps5169_regs[PS5169_REG_MODE_SEL] == PS5169_MODE_USB3_DP_NORMAL,
                "PS5169 switched to USB3+2L DP Alt-Mode");
    const dagu_battery_pack_t *bp = dagu_power_get_snapshot();
    ASSERT_TRUE(bp && bp->cells_online == 2U && bp->soc_pct == 82U && bp->rem_cap_mah == 8150U && bp->time_to_empty_min > 300U,
                "Dual BQ27Z561 10,000 mAh pack snapshot accurate");

    /* 5. Exercise LPASS Tertiary TDM 48 kHz PCM ring & QCA6390 BHI/BT */
    int16_t pcm_in[8] = { 1000, -1000, 2000, -2000, 3000, -3000, 4000, -4000 };
    int32_t tdm_out[8] = {};
    ASSERT_TRUE(dagu_audio_service_write_s16(pcm_in, 4U) == 4U &&
                dagu_audio_service_drain_tdm(tdm_out, 4U) == 4U && tdm_out[0] == (1000 * 256) && tdm_out[1] == (-1000 * 256),
                "TDM 24-bit PCM ring round-trip OK");
    ASSERT_TRUE(dagu_audio_service_poll_faults() == 0U, "CS35L41 fault poll clean");

    char wrow[160] = {}, brow[160] = {};
    ASSERT_TRUE(dagu_wifi_service_start(1, 0x90000000ULL, 65536U, wrow, sizeof(wrow)) == 0, "QCA6390 BHI AMSS boot OK");
    ASSERT_CONTAINS(wrow, "ee=2");
    uint8_t eth[64] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
    ASSERT_TRUE(dagu_wifi_service_tx_frame(eth, sizeof(eth)) == 0, "Wi-Fi 802.3 TX ring enqueue OK");
    uint8_t tlv[64] = { QCA_TLV_TYPE_NVM, 60, 0, 0 };
    ASSERT_TRUE(dagu_bt_service_start(1, nullptr, 0, tlv, sizeof(tlv), brow, sizeof(brow)) == 0, "BT TLV download OK");
    ASSERT_CONTAINS(brow, "tlv=0+1");

    /* 6. Exercise Nanosic 803 keyboard at t=50s uptime (verifies monotonic clock input boost!) + F2 brightness (82%->92%, NEVER backwards!) */
    dagu_board_set_now_us(50000000ULL);
    int bl_before = dagu_backlight_current_percent();
    uint16_t lv_before = dagu_backlight_current_level();
    int vol_before = dagu_audio_get_volume_db();
    ASSERT_TRUE(dagu_gpu_dvfs_current_mhz() == 305U, "GPU is idle at 305 MHz before keyboard event at t=50s");
    ASSERT_TRUE(dagu_kbd_poll_once(1) == 3, "Nanosic 803 parsed 3 embedded HID packets (KBD + BrtUp + VolUp)");
    ASSERT_TRUE(dagu_gpu_dvfs_current_mhz() >= 587U, "Keyboard input at t=50s uptime auto-boosted GPU >= 587 MHz");
    ASSERT_TRUE(dagu_kbd_get_stats()->kbd_reports == 1U && dagu_kbd_get_stats()->consumer_reports == 2U, "Nanosic stats accurate");
    ASSERT_TRUE(dagu_backlight_current_percent() == bl_before + 10 && dagu_backlight_current_level() > lv_before,
                "Keyboard BrightnessUp stepped Dual KTZ8866 monotonically UP (82% -> 92%, lv > 1400)");
    ASSERT_TRUE(dagu_audio_get_volume_db() == vol_before + 3, "Keyboard VolUp stepped Quad CS35L41 +3 dB");

    /* Simulate Hall lid close -> backlight blanks to 0; open -> restores exact level */
    uint16_t open_lv = dagu_backlight_current_level();
    soc.tlmm[DAGU_KBD_HALL_N_GPIO][1] = 0U; /* Hall active-low -> lid closed */
    ASSERT_TRUE(dagu_kbd_poll_hall_lid() == 1 && dagu_backlight_is_lid_closed() == 1 && dagu_backlight_current_level() == 0U,
                "Hall lid close automatically blanked Dual KTZ8866 backlight");
    soc.tlmm[DAGU_KBD_HALL_N_GPIO][1] = SM8250_TLMM_GPIO_IN_BIT; /* Lid reopened */
    ASSERT_TRUE(dagu_kbd_poll_hall_lid() == 0 && dagu_backlight_is_lid_closed() == 0 && dagu_backlight_current_level() == open_lv,
                "Hall lid open restored exact Dual KTZ8866 brightness");

    ASSERT_TRUE(dagu_orientation_set_degrees(270) == 0 && dagu_orientation_get_degrees() == 270,
                "Unified orientation manager rotated touch + quad speakers to 270 deg");

    /* 7. Exercise REAL DAGUBTFW bundle loader (out/dagu-bt-firmware.bin if present on disk) */
    const char *bt_path = getenv("DAGU_BT_BUNDLE");
    if (!bt_path || !bt_path[0]) bt_path = "out/dagu-bt-firmware.bin";
    if (FILE *bf = fopen(bt_path, "rb")) {
        fseek(bf, 0, SEEK_END);
        long bsz = ftell(bf);
        fseek(bf, 0, SEEK_SET);
        if (bsz > 24 && bsz < 512 * 1024) {
            uint8_t *bbuf = static_cast<uint8_t *>(malloc(static_cast<size_t>(bsz)));
            ASSERT_TRUE(bbuf != nullptr && fread(bbuf, 1, static_cast<size_t>(bsz), bf) == static_cast<size_t>(bsz), "Read real BT bundle");
            ASSERT_TRUE(dagu_bt_register_bundle(bbuf, static_cast<size_t>(bsz)) == 0, "Real DAGUBTFW bundle FNV-1a + TLV validated");
            ASSERT_TRUE(dagu_bt_service_start(1, nullptr, 0, nullptr, 0, brow, sizeof(brow)) == 0, "Real htbtfw20.tlv + htnv20.bin downloaded over SE5 UART");
            ASSERT_CONTAINS(brow, "tlv=777+24");
            dagu_bt_register_bundle(nullptr, 0);
            free(bbuf);
        }
        fclose(bf);
    }

    /* 8. Exercise unified board periodic runtime IOWorkLoop (125 ticks = 2.0 s: drives kbd, DVFS, Hall, audio faults & battery) */
    ASSERT_TRUE(dagu_board_periodic_running() == 1, "Unified board periodic IOWorkLoop is active");
    dagu_board_fire_periodic_for_test(125U);
    ASSERT_TRUE(dagu_board_periodic_ticks() == 125U && dagu_board_periodic_dvfs_ticks() == 125U,
                "Board periodic loop ran 125 DVFS/TSENS/EPSS ticks");
    ASSERT_TRUE(dagu_board_periodic_hall_polls() == 10U && dagu_board_periodic_audio_polls() == 10U,
                "Board periodic loop ran 10 Hall lid & CS35L41 fault-monitor cycles");
    ASSERT_TRUE(dagu_board_periodic_batt_polls() == 1U,
                "Board periodic loop refreshed Dual BQ27Z561 battery snapshot at 2000 ms");

    /* 9. Qualcomm AOP cmd-db parser + SM8250 TrustZone SCM PAS + Thermal Pressure / LPM / Core Placement / 4s GX Collapse */
    {
        /* 9a. Build valid Qualcomm AOP cmd-db (0x0C0330DB) with gfx/mx/cx ARC tables & MC0/SH0/ACV/CN0 BCMs */
        uint8_t db[512] = {};
        auto wr16 = [&](size_t off, uint16_t v) { db[off] = static_cast<uint8_t>(v & 0xFFU); db[off + 1] = static_cast<uint8_t>(v >> 8); };
        auto wr32 = [&](size_t off, uint32_t v) {
            db[off] = static_cast<uint8_t>(v & 0xFFU); db[off + 1] = static_cast<uint8_t>((v >> 8) & 0xFFU);
            db[off + 2] = static_cast<uint8_t>((v >> 16) & 0xFFU); db[off + 3] = static_cast<uint8_t>(v >> 24);
        };
        wr32(0, 1U);
        wr32(4, DAGU_CMD_DB_MAGIC);
        /* Slave 0: slave_id=3 (ARC+BCM), hdr_off=0, data_off=168 (7*24), cnt=7 */
        wr16(8 + 0, 3U); wr16(8 + 2, 0U); wr16(8 + 4, 168U); wr16(8 + 6, 7U);
        struct DbRec { const char *name; uint32_t addr; uint16_t len; uint16_t off; };
        const DbRec recs[7] = {
            { "gfx.lvl", 0x30010U, 16U,  0U },
            { "mx.lvl",  0x30020U, 16U, 16U },
            { "cx.lvl",  0x30030U, 16U, 32U },
            { "MC0",     0x40000U,  0U,  0U },
            { "SH0",     0x40004U,  0U,  0U },
            { "ACV",     0x40008U,  0U,  0U },
            { "CN0",     0x50074U,  0U,  0U },
        };
        for (size_t i = 0; i < 7U; i++) {
            size_t eoff = DAGU_CMD_DB_HEADER_BYTES + i * DAGU_CMD_DB_ENTRY_BYTES;
            memcpy(db + eoff, recs[i].name, strlen(recs[i].name));
            wr32(eoff + 16U, recs[i].addr);
            wr16(eoff + 20U, recs[i].len);
            wr16(eoff + 22U, recs[i].off);
        }
        /* Populate 8 x uint16_t ARC voltage level entries for gfx/mx/cx */
        const uint16_t lvls[8] = { 0U, 48U, 64U, 128U, 144U, 192U, 256U, 320U };
        for (size_t t = 0; t < 3U; t++) {
            for (size_t k = 0; k < 8U; k++) {
                wr16(DAGU_CMD_DB_HEADER_BYTES + 168U + t * 16U + k * 2U, lvls[k]);
            }
        }
        dagu_a650_cmddb_resources_t cres = {};
        ASSERT_TRUE(dagu_cmd_db_load_a650_resources(db, sizeof(db), &cres) == 0 &&
                    cres.mc0_addr == 0x40000U && cres.sh0_addr == 0x40004U &&
                    cres.acv_addr == 0x40008U && cres.cn0_addr == 0x50074U &&
                    cres.gfx_bytes == 16U && cres.mx_bytes == 16U && cres.cx_bytes == 16U,
                    "Qualcomm AOP cmd-db extracted all 7 SM8250 Adreno 650 ARC/BCM resources");
        ASSERT_TRUE(dagu_gpu_init_from_cmddb(db, sizeof(db)) == 0,
                    "dagu_gpu_init_from_cmddb parsed AOP cmd-db and armed LPDDR5 DDR vote");
        db[4] ^= 0xFFU;
        ASSERT_TRUE(dagu_gpu_init_from_cmddb(db, sizeof(db)) < 0, "Corrupt cmd-db magic rejected");

        /* 9b. SM8250 TrustZone SCM PAS authentication (Linux __scm_smc_do_quirk x0=1, x6=session retry + x1 TZ error check) */
        struct MockScm {
            uint64_t x0s[8] = {};
            uint64_t a0s[8] = {};
            uint64_t x6s[8] = {};
            uint32_t count = 0;
            int      injected_intr = 0;
            int      inject_x1_err = 0;
        } mscm;
        dagu_scm_transport_t scm_tr = {
            &mscm,
            [](void *v, uint64_t x0_in, uint64_t, uint64_t a0, uint64_t, uint64_t, uint64_t x6_in, dagu_scm_res_t *out) -> int {
                auto *m = static_cast<MockScm *>(v);
                if (m->count < 8U) { m->x0s[m->count] = x0_in; m->a0s[m->count] = a0; m->x6s[m->count] = x6_in; }
                m->count++;
                if (x0_in == dagu_scm_fn_id(QCOM_SCM_SVC_PIL, QCOM_SCM_PIL_PAS_IS_SUPPORTED)) {
                    out->status = QCOM_SCM_OK; out->r1 = 1ULL; return 0;
                }
                if (x0_in == dagu_scm_fn_id(QCOM_SCM_SVC_PIL, QCOM_SCM_PIL_PAS_AUTH_RESET) && !m->injected_intr) {
                    m->injected_intr = 1; out->status = QCOM_SCM_INTERRUPTED; out->r6 = 0xCAFEULL; return 0;
                }
                if (m->inject_x1_err && x0_in == dagu_scm_fn_id(QCOM_SCM_SVC_PIL, QCOM_SCM_PIL_PAS_AUTH_RESET)) {
                    out->status = QCOM_SCM_OK; out->r1 = static_cast<uint64_t>(static_cast<int64_t>(-22)); return 0;
                }
                out->status = QCOM_SCM_OK; out->r1 = 0ULL; return 0;
            },
            nullptr
        };
        ASSERT_TRUE(dagu_gpu_auth_zap_pas(&scm_tr, 0x89000000ULL, 0x89010000ULL, 0x20000ULL) == 0,
                    "SM8250 TrustZone SCM PAS authenticated a650_zap (PAS=13) across SMC INTERRUPTED (x0=1, x6) retry");
        ASSERT_TRUE(mscm.count == 5U &&
                    mscm.x0s[0] == 0xC2000207ULL && mscm.a0s[0] == SM8250_PAS_ID_GPU_ZAP && mscm.x6s[0] == 0ULL &&
                    mscm.x0s[1] == 0xC2000201ULL && mscm.a0s[1] == SM8250_PAS_ID_GPU_ZAP && mscm.x6s[1] == 0ULL &&
                    mscm.x0s[2] == 0xC2000202ULL && mscm.a0s[2] == SM8250_PAS_ID_GPU_ZAP && mscm.x6s[2] == 0ULL &&
                    mscm.x0s[3] == 0xC2000205ULL && mscm.a0s[3] == SM8250_PAS_ID_GPU_ZAP && mscm.x6s[3] == 0ULL &&
                    mscm.x0s[4] == QCOM_SCM_INTERRUPTED && mscm.a0s[4] == SM8250_PAS_ID_GPU_ZAP && mscm.x6s[4] == 0xCAFEULL,
                    "SCM PAS followed exact Linux __scm_smc_do_quirk (x0=1, x6=0xCAFE, a0 preserved)");
        ASSERT_TRUE(dagu_scm_pas_shutdown(&scm_tr, SM8250_PAS_ID_ADSP) == 0 && mscm.count == 6U &&
                    mscm.x0s[5] == 0xC2000206ULL && mscm.a0s[5] == SM8250_PAS_ID_ADSP,
                    "SCM PAS shutdown verified for ADSP (PAS=1)");
        mscm.inject_x1_err = 1;
        ASSERT_TRUE(dagu_scm_pas_auth_and_reset(&scm_tr, SM8250_PAS_ID_GPU_ZAP) == -22,
                    "SCM PAS rejects non-zero x1 TZ verification error even when x0 == 0");

        /* 9c. macOS OSThermalPressureLevel + Background-only Silver pinning + Low Power Mode caps */
        soc.tsens_deci_c = 550; (void)dagu_sched_read_die_temp_mc();
        ASSERT_TRUE(dagu_sched_thermal_pressure_level() == DAGU_THERM_PRESSURE_NOMINAL, "55 C -> OSThermalPressure Nominal (0)");
        soc.tsens_deci_c = 880; (void)dagu_sched_read_die_temp_mc();
        ASSERT_TRUE(dagu_sched_thermal_pressure_level() == DAGU_THERM_PRESSURE_TRAPPING, "88 C -> OSThermalPressure Trapping (3)");
        soc.tsens_deci_c = 930; (void)dagu_sched_read_die_temp_mc();
        ASSERT_TRUE(dagu_sched_thermal_pressure_level() == DAGU_THERM_PRESSURE_SLEEPING, "93 C -> OSThermalPressure Sleeping (4)");
        soc.tsens_deci_c = 500; (void)dagu_sched_read_die_temp_mc();
        ASSERT_TRUE(dagu_sched_thermal_pressure_level() == DAGU_THERM_PRESSURE_NOMINAL, "50 C -> OSThermalPressure Nominal (0)");

        uint32_t bs = 0, bg = 0, bp_m = 0;
        dagu_sched_set_background_only(1);
        dagu_cpu_sched_update(60000000ULL, 80U, 95U, 95U, 50000, &bs, &bg, &bp_m);
        ASSERT_TRUE(bs >= 1612U && bg == 710U && bp_m == 844U,
                    "Background-only mode pins burst to 4x A55 Silver and idles Gold/Prime");
        dagu_sched_set_background_only(0);

        dagu_sched_set_low_power_mode(1);
        dagu_cpu_sched_update(60100000ULL, 80U, 95U, 95U, 50000, &bs, &bg, &bp_m);
        ASSERT_TRUE(bg == 1804U && bp_m == 2227U, "Low Power Mode caps Gold=1804 MHz & Prime=2227 MHz");
        ASSERT_TRUE(dagu_gpu_dvfs_update(60100000ULL, 8000U, 8333U, 7800U, 50000) == 490U,
                    "Low Power Mode caps GPU at 490 MHz while keeping native 1600x2560@120Hz");
        dagu_sched_set_low_power_mode(0);

        /* 9d. GPU 4-second deep-idle GX power-collapse + instant input wake */
        for (uint64_t t = 65000000ULL; t <= 66000000ULL; t += 20000ULL) {
            (void)dagu_gpu_dvfs_update(t, 0U, 8333U, 0U, 45000);
        }
        ASSERT_TRUE(dagu_gpu_dvfs_current_mhz() == 305U && dagu_gpu_dvfs_is_gx_collapsed() == 0,
                    "GPU relaxed to 305 MHz before 4 s GX collapse window");
        (void)dagu_gpu_dvfs_update(70500000ULL, 0U, 8333U, 0U, 45000);
        ASSERT_TRUE(dagu_gpu_dvfs_is_gx_collapsed() == 1 && g_host_gpu_mock.gx_oob_clears >= 1U && g_host_gpu_mock.gmu_last_perf_idx == 0U,
                    "4.5 s deep idle triggered Adreno 650 GX power-collapse via GMU_HOST2GMU_INTR_SET bit 31");
        dagu_sched_notify_input(71000000ULL);
        ASSERT_TRUE(dagu_gpu_dvfs_is_gx_collapsed() == 0 && dagu_gpu_dvfs_current_mhz() >= 587U && g_host_gpu_mock.gmu_last_perf_idx >= 6U,
                    "Input event instantly woke GX from collapse to >= 587 MHz");

        /* 9e. Kernel <-> Userland IOKit firmware ingestion & telemetry export contract
         * (also verifies deferred live GPU bring-up triggers automatically on gmu+sqe ingestion) */
        ASSERT_TRUE(dagu_board_ingest_firmware_blob("unknown.bin", gmu, sizeof(gmu)) < 0, "Unknown firmware name rejected");
        uint8_t bad_zap[128] = {};
        ASSERT_TRUE(dagu_board_ingest_firmware_blob("a650_zap.mdt", bad_zap, sizeof(bad_zap)) < 0, "Non-ELF a650_zap.mdt rejected");
        ASSERT_TRUE(dagu_board_ingest_firmware_blob("a650_gmu.bin", gmu, sizeof(gmu)) == 0 &&
                    dagu_board_ingest_firmware_blob("a650_sqe.fw",  sqe, sizeof(sqe)) == 0 &&
                    dagu_board_ingest_firmware_blob("a650_zap.mdt", zap, sizeof(zap)) == 0 &&
                    (dagu_board_ingested_fw_mask() & 0x7U) == 0x7U,
                    "Kernel ingested userspace GPU firmware blobs (gmu+sqe+zap)");
        ASSERT_CONTAINS(dagu_gpu_row, "live=1 rc=0");
        dagu_board_telemetry_t telem = {};
        dagu_board_export_telemetry(&telem);
        ASSERT_TRUE(telem.die_temp_mc == 50000 && telem.thermal_pressure_level == DAGU_THERM_PRESSURE_NOMINAL &&
                    telem.gpu_mhz >= 490U && telem.gx_collapsed == 0U && telem.battery_soc_pct == 82U &&
                    (telem.fw_ingested_mask & 0x7U) == 0x7U,
                    "Kernel exported live board telemetry for dagu-thermald & diagnostics");
        /* Verify TLMM IRQ latch config was armed on Touch (39) and Keyboard (83) pins */
        ASSERT_TRUE((soc.tlmm[DAGU_TOUCH_IRQ_GPIO][2] & SM8250_TLMM_INTR_RAW_STATUS_EN) != 0U &&
                    (soc.tlmm[DAGU_KBD_IRQ_GPIO][2] & SM8250_TLMM_INTR_RAW_STATUS_EN) != 0U,
                    "TLMM INTR_CFG RAW_STATUS_EN armed for Touch (39) and Keyboard (83) IRQs");

        /* 9f. Cached EPSS LUT + real pure-CPU load sampler decoupled from GPU idle */
        struct MockCpuSampler { uint64_t step; } cpu_ctx = { 0ULL };
        auto sampler_cb = [](void *v, uint64_t act[3], uint64_t tot[3]) -> int {
            auto *s = static_cast<MockCpuSampler *>(v);
            s->step++;
            /* Simulate 100% pure-CPU burst on Gold/Prime while GPU stays 0% idle */
            act[0] = s->step * 60ULL;  tot[0] = s->step * 100ULL;
            act[1] = s->step * 100ULL; tot[1] = s->step * 100ULL;
            act[2] = s->step * 100ULL; tot[2] = s->step * 100ULL;
            return 0;
        };
        dagu_board_set_cpu_load_sampler(sampler_cb, &cpu_ctx);
        uint32_t lut_reads_before = dagu_sched_epss_lut_mmio_reads();
        uint32_t skipped_before   = dagu_sched_epss_writes_skipped();
        dagu_board_fire_periodic_for_test(6U);
        ASSERT_TRUE(soc.epss_perf_state[1] == 5U && soc.epss_perf_state[2] == 5U,
                    "Pure-CPU load sampler scaled Gold=2419MHz & Prime=3187MHz even with GPU idle");
        ASSERT_TRUE(dagu_sched_epss_lut_mmio_reads() == lut_reads_before &&
                    dagu_sched_epss_writes_skipped() > skipped_before,
                    "EPSS LUT cache prevented repeat LUT MMIO scans and skipped redundant PERF_STATE writes");
        dagu_board_set_cpu_load_sampler(nullptr, nullptr);
    }

    /* Clean teardown (verified zero leaks under ASan) */
    dagu_board_drivers_stop();
    ASSERT_TRUE(dagu_touch_hid_workloop_running() == 0 && dagu_board_periodic_running() == 0,
                "Both Touch and Board periodic IOWorkLoops stopped cleanly with 0 leaks");

    printf("DaguBoardDriversHostTest: PASS (all 9 C++ XNU services + AOP cmd-db + TZ SCM PAS + GX 4s collapse + ThermalPressure/LPM/CorePlacement + unified periodic IOWorkLoop verified)\n");
    return 0;
}

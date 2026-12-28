// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure-C Adreno 650 GPU / GMU / ArmSmmu4K / Metal Bring-Up Orchestrator
 * for Xiaomi Pad 5 Pro 12.4 (dagu / 22081281AC, SM8250-AC).
 *
 * All MMIO windows, IRQs, and IOMMU stream masks match dagu's live FDT (bootimg/dagu.dtb):
 *   - KGSL 3D0:   0x03D00000 (0x40000), chip_id 0x06050002 (Adreno 650.2)
 *   - GMU Core:   0x03D6A000 (0x30000), HFI IRQ 304, GMU IRQ 305
 *   - GPU_CC:     0x03D90000 (0x09000)
 *   - GPU_SMMU:   0x03DA0000 (0x10000), GPU streams {0, 1, 0x400, 0x401}, GMU streams {5, 0x405}
 *   - RSCC:       0x03DE0000 (0x10000)
 *   - GMU PDC:    0x0B290000 (0x10000), PDC_SEQ 0x0B490000 (0x10000)
 *
 * Zero XNU kernel dependencies: compiles identically inside XNU IOKit and host tests.
 */
#ifndef DAGU_GPU_ADRENO650_H
#define DAGU_GPU_ADRENO650_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "DaguBoardHardware.h"
#include "DaguTlmmSm8250.h"

#ifdef __cplusplus
extern "C" {
#endif

/* GPU_CC CX / GX GDSC & clock status offsets (verified against Linux gpucc-sm8250.c) */
#define DAGU_GPUCC_GX_GDSCR         0x100CU
#define DAGU_GPUCC_CX_GDSCR         0x106CU
#define DAGU_GPUCC_GDSCR_PWR_ON     (1U << 31)
#define DAGU_GPUCC_GDSCR_SW_COLLAPSE (1U << 0)

/* Firmware image size bounds */
#define DAGU_A650_SQE_MIN_BYTES     0x4000U
#define DAGU_A650_SQE_MAX_BYTES     0x20000U
#define DAGU_A650_GMU_MIN_BYTES     0x1000U
#define DAGU_A650_GMU_MAX_BYTES     0x100000U
#define DAGU_A650_ZAP_MIN_BYTES     64U

#define DAGU_GPU_OPP_LEVELS         7U

typedef enum dagu_gpu_stage {
    DAGU_GPU_STAGE_IDLE       = 0,
    DAGU_GPU_STAGE_FW_CHECK   = 1,
    DAGU_GPU_STAGE_CX_POWER   = 2,
    DAGU_GPU_STAGE_GMU_SMMU   = 3,
    DAGU_GPU_STAGE_GMU_START  = 4,
    DAGU_GPU_STAGE_GX_POWER   = 5,
    DAGU_GPU_STAGE_GPU_SMMU   = 6,
    DAGU_GPU_STAGE_PUBLISH    = 7,
    DAGU_GPU_STAGE_READY      = 8,
} dagu_gpu_stage_t;

typedef struct dagu_gpu_opp {
    uint8_t  perf_index;
    uint32_t freq_mhz;
    uint32_t bus_bw_mbps;
} dagu_gpu_opp_t;

typedef struct dagu_gpu_fw_bundle {
    const uint8_t *sqe_fw;
    size_t         sqe_bytes;
    const uint8_t *gmu_fw;
    size_t         gmu_bytes;
    const uint8_t *zap_mdt;
    size_t         zap_bytes;
} dagu_gpu_fw_bundle_t;

typedef struct dagu_gpu_ops {
    void *ctx;
    int (*enable_cx_clocks)(void *ctx);
    int (*bringup_gmu_smmu)(void *ctx, const uint32_t *sids, size_t count);
    int (*cold_start_gmu)(void *ctx, const uint8_t *gmu_fw, size_t gmu_bytes);
    int (*power_on_gx)(void *ctx, uint8_t perf_index);
    int (*bringup_gpu_smmu)(void *ctx, const uint32_t *sids, size_t count);
    int (*upload_sqe_and_ring)(void *ctx, const uint8_t *sqe_fw, size_t sqe_bytes);
    int (*publish_metal_service)(void *ctx, uint32_t chip_id);
} dagu_gpu_ops_t;

typedef struct dagu_gpu_bringup_result {
    dagu_gpu_stage_t stage_reached;
    int              status;          /* 0 = OK, <0 = stage failure */
    uint32_t         chip_id;
    uint32_t         sqe_version;
    uint8_t          initial_perf_idx;
    uint32_t         initial_freq_mhz;
    uint8_t          metal_published;
} dagu_gpu_bringup_result_t;

/* SM8250-AC Adreno 650 OPP table (matches A650Gmu.c A650GmuBuildStartup 305..670 MHz exact levels) */
static inline const dagu_gpu_opp_t *
dagu_gpu_opp_table(void)
{
    static const dagu_gpu_opp_t kOpp[DAGU_GPU_OPP_LEVELS] = {
        { 1U, 305U, 1524U },
        { 2U, 400U, 2086U },
        { 3U, 442U, 2597U },
        { 4U, 490U, 3143U },
        { 5U, 525U, 4220U },
        { 6U, 587U, 5412U },
        { 7U, 670U, 7216U },
    };
    return kOpp;
}

/* Exact dagu.dtb SMMU stream tables */
static inline void
dagu_gpu_get_streams(uint32_t gpu_sids[DAGU_GPU_STREAM_COUNT], uint32_t gmu_sids[DAGU_GMU_STREAM_COUNT])
{
    if (gpu_sids) {
        gpu_sids[0] = 0x000U;
        gpu_sids[1] = 0x001U;
        gpu_sids[2] = 0x400U;
        gpu_sids[3] = 0x401U;
    }
    if (gmu_sids) {
        gmu_sids[0] = 0x005U;
        gmu_sids[1] = 0x405U;
    }
}

/* Validate a650_sqe.fw, a650_gmu.bin, and optional a650_zap.mdt ELF header */
static inline int
dagu_gpu_validate_firmware(const dagu_gpu_fw_bundle_t *fw, uint32_t *sqe_ver_out)
{
    if (!fw || !fw->sqe_fw || !fw->gmu_fw) return -1;
    if (fw->sqe_bytes < DAGU_A650_SQE_MIN_BYTES || fw->sqe_bytes > DAGU_A650_SQE_MAX_BYTES || (fw->sqe_bytes & 3U))
        return -2;
    if (fw->gmu_bytes < DAGU_A650_GMU_MIN_BYTES || fw->gmu_bytes > DAGU_A650_GMU_MAX_BYTES || (fw->gmu_bytes & 3U))
        return -3;

    /* First dword of a650_sqe.fw is the microcode version (non-zero, not 0xFFFFFFFF) */
    uint32_t ver = (uint32_t)fw->sqe_fw[0]
                 | ((uint32_t)fw->sqe_fw[1] << 8)
                 | ((uint32_t)fw->sqe_fw[2] << 16)
                 | ((uint32_t)fw->sqe_fw[3] << 24);
    if (ver == 0U || ver == 0xFFFFFFFFU) return -4;

    /* Optional ZAP shader MDT must carry standard ELF magic 0x7F 'E' 'L' 'F' */
    if (fw->zap_mdt) {
        if (fw->zap_bytes < DAGU_A650_ZAP_MIN_BYTES) return -5;
        if (fw->zap_mdt[0] != 0x7FU || fw->zap_mdt[1] != 'E' || fw->zap_mdt[2] != 'L' || fw->zap_mdt[3] != 'F')
            return -6;
    }
    if (sqe_ver_out) *sqe_ver_out = ver;
    return 0;
}

/* Execute the full 7-stage Adreno 650 + Metal bring-up sequence with deterministic stage tracking */
static inline int
dagu_gpu_run_bringup(const dagu_gpu_ops_t *ops, const dagu_gpu_fw_bundle_t *fw,
                     uint8_t initial_perf_idx, dagu_gpu_bringup_result_t *res)
{
    uint32_t gpu_sids[DAGU_GPU_STREAM_COUNT];
    uint32_t gmu_sids[DAGU_GMU_STREAM_COUNT];
    if (!res) return -1;
    memset(res, 0, sizeof(*res));
    res->chip_id = DAGU_GPU_CHIP_ID;
    if (!ops || !fw || !ops->enable_cx_clocks || !ops->bringup_gmu_smmu ||
        !ops->cold_start_gmu || !ops->power_on_gx || !ops->bringup_gpu_smmu ||
        !ops->upload_sqe_and_ring || !ops->publish_metal_service) {
        res->status = -1;
        return -1;
    }

    if (initial_perf_idx < 1U || initial_perf_idx > DAGU_GPU_OPP_LEVELS) initial_perf_idx = 1U;
    res->initial_perf_idx = initial_perf_idx;
    res->initial_freq_mhz = dagu_gpu_opp_table()[initial_perf_idx - 1U].freq_mhz;
    dagu_gpu_get_streams(gpu_sids, gmu_sids);

    res->stage_reached = DAGU_GPU_STAGE_FW_CHECK;
    int rc = dagu_gpu_validate_firmware(fw, &res->sqe_version);
    if (rc != 0) { res->status = rc; return rc; }

    res->stage_reached = DAGU_GPU_STAGE_CX_POWER;
    rc = ops->enable_cx_clocks(ops->ctx);
    if (rc != 0) { res->status = rc; return rc; }

    res->stage_reached = DAGU_GPU_STAGE_GMU_SMMU;
    rc = ops->bringup_gmu_smmu(ops->ctx, gmu_sids, DAGU_GMU_STREAM_COUNT);
    if (rc != 0) { res->status = rc; return rc; }

    res->stage_reached = DAGU_GPU_STAGE_GMU_START;
    rc = ops->cold_start_gmu(ops->ctx, fw->gmu_fw, fw->gmu_bytes);
    if (rc != 0) { res->status = rc; return rc; }

    res->stage_reached = DAGU_GPU_STAGE_GX_POWER;
    rc = ops->power_on_gx(ops->ctx, initial_perf_idx);
    if (rc != 0) { res->status = rc; return rc; }

    res->stage_reached = DAGU_GPU_STAGE_GPU_SMMU;
    rc = ops->bringup_gpu_smmu(ops->ctx, gpu_sids, DAGU_GPU_STREAM_COUNT);
    if (rc != 0) { res->status = rc; return rc; }

    rc = ops->upload_sqe_and_ring(ops->ctx, fw->sqe_fw, fw->sqe_bytes);
    if (rc != 0) { res->status = rc; return rc; }

    res->stage_reached = DAGU_GPU_STAGE_PUBLISH;
    rc = ops->publish_metal_service(ops->ctx, DAGU_GPU_CHIP_ID);
    if (rc != 0) { res->status = rc; return rc; }

    res->metal_published = 1U;
    res->stage_reached = DAGU_GPU_STAGE_READY;
    res->status = 0;
    return 0;
}

/* ---- SM8250 LLCC v2 (drivers/soc/qcom/llcc-qcom.c) & Adreno 650 UBWC 4.0 (a6xx_gpu.c / a6xx.xml) ---- */
#define SM8250_LLCC_SCID_GPUHTW       11U   /* 1024 KiB GPU Hardware Table Walker slice */
#define SM8250_LLCC_SCID_GPU          12U   /* 1024 KiB GPU Data slice */
#define LLCC_TRP_ACT_CTRLn(sid)       ((uint64_t)(sid) * 0x1000ULL)
#define LLCC_TRP_STATUSn(sid)         (0x4ULL + (uint64_t)(sid) * 0x1000ULL)
#define LLCC_ACT_CTRL_ACTIVATE_TRIG   ((1U << 1) | 1U) /* (ACT_CTRL_OPCODE_ACTIVATE<<1)|ACT_TRIG */
#define LLCC_ACT_CTRL_ACTIVATE_CLR    (1U << 1)
#define LLCC_STATUS_ACTIVATE_BUSY     (1U << 0)

/* KGSL byte offsets (dword offset * 4, verified against Linux v6.12 a6xx.xml) */
#define A6XX_REG_RBBM_NC_MODE_CNTL    (0x0534U * 4U) /* 0x014D0 */
#define A6XX_REG_UCHE_MODE_CNTL       (0x0E01U * 4U) /* 0x03804 */
#define A6XX_REG_GBIF_SCACHE_CNTL1    (0x3C02U * 4U) /* 0x0F008 */
#define A6XX_REG_RB_NC_MODE_CNTL      (0x8E08U * 4U) /* 0x23820 */
#define A6XX_REG_SP_NC_MODE_CNTL      (0xAE02U * 4U) /* 0x2B808 */
#define A6XX_REG_TPL1_NC_MODE_CNTL    (0xB604U * 4U) /* 0x2D810 */

/* Exact Linux v6.12 a6xx_set_ubwc_config() values for dagu Adreno 650 (HBB=16, MAL=32, UBWC 4.0, 8ch macrotile) */
#define DAGU_A650_HBB                 16U
#define DAGU_A650_UBWC_VERSION        4U
#define DAGU_A650_UBWC_SWIZZLE        0x6U
#define DAGU_A650_MACROTILE_MODE      1U
#define DAGU_A650_GMEM_BYTES          (3U * 1024U * 1024U)
#define DAGU_A650_BO_POOL_MIB         256U  /* Contiguous Write-Combine pool (eliminates 90-130ms stalls) */

#define DAGU_A650_RB_NC_VAL           0x00000816U /* rgb565_pred=1, amsbc=1, hbb_lo=3 */
#define DAGU_A650_TPL1_NC_VAL         0x00000006U /* hbb_lo=3 */
#define DAGU_A650_SP_NC_VAL           0x00000026U /* uavflagprd_inv=2, hbb_lo=3 */
#define DAGU_A650_UCHE_MODE_VAL       0x00600000U /* hbb_lo=3 << 21 */
#define DAGU_A650_RBBM_NC_VAL         0x00000001U /* macrotile_mode=1 (8-channel LPDDR5) */
#define DAGU_A650_GBIF_SCACHE1_VAL    ((12U << 0) | (12U << 5) | (12U << 10) | (12U << 15) | (12U << 20))

typedef struct dagu_gpu_tune_result {
    uint8_t  llcc_gpu_active;
    uint8_t  llcc_htw_active;
    uint8_t  ubwc4_programmed;
    uint32_t gbif_scache_cntl1;
    uint32_t pool_mib_requested;
} dagu_gpu_tune_result_t;

static inline int
dagu_llcc_activate_slice(const dagu_mmio_ops_t *mmio, uint32_t scid)
{
    if (!mmio || !mmio->read32 || !mmio->write32) return -1;
    uint64_t ctrl = DAGU_LLCC_BCAST_BASE + LLCC_TRP_ACT_CTRLn(scid);
    uint64_t stat = DAGU_LLCC_BCAST_BASE + LLCC_TRP_STATUSn(scid);
    mmio->write32(mmio->ctx, ctrl, LLCC_ACT_CTRL_ACTIVATE_TRIG);
    mmio->write32(mmio->ctx, ctrl, LLCC_ACT_CTRL_ACTIVATE_CLR);
    for (uint32_t i = 0; i < 100U; i++) {
        uint32_t st = mmio->read32(mmio->ctx, stat);
        if ((st & LLCC_STATUS_ACTIVATE_BUSY) == 0U) return 0;
        if (mmio->delay_us) mmio->delay_us(mmio->ctx, 5U);
    }
    return -2;
}

/* Activate SM8250 LLCC GPU (SCID 12) + GPUHTW (SCID 11) slices and program A650 UBWC 4.0 HBB=16 */
static inline int
dagu_gpu_tune_llcc_and_ubwc(const dagu_mmio_ops_t *mmio, dagu_gpu_tune_result_t *out)
{
    if (!mmio || !mmio->read32 || !mmio->write32) return -1;
    dagu_gpu_tune_result_t local;
    memset(&local, 0, sizeof(local));
    local.pool_mib_requested = DAGU_A650_BO_POOL_MIB;

    if (dagu_llcc_activate_slice(mmio, SM8250_LLCC_SCID_GPU) == 0) {
        local.llcc_gpu_active = 1U;
    }
    if (dagu_llcc_activate_slice(mmio, SM8250_LLCC_SCID_GPUHTW) == 0) {
        local.llcc_htw_active = 1U;
    }
    if (local.llcc_gpu_active) {
        uint32_t cur = mmio->read32(mmio->ctx, DAGU_GPU_KGSL_BASE + A6XX_REG_GBIF_SCACHE_CNTL1);
        uint32_t next = (cur & ~0x01FFFFFFU) | (DAGU_A650_GBIF_SCACHE1_VAL & 0x01FFFFFFU);
        mmio->write32(mmio->ctx, DAGU_GPU_KGSL_BASE + A6XX_REG_GBIF_SCACHE_CNTL1, next);
        local.gbif_scache_cntl1 = next;
    }

    /* Program exact A650 UBWC 4.0 + HBB=16 + 8-channel macrotile registers (Linux a6xx_set_ubwc_config) */
    mmio->write32(mmio->ctx, DAGU_GPU_KGSL_BASE + A6XX_REG_RB_NC_MODE_CNTL,   DAGU_A650_RB_NC_VAL);
    mmio->write32(mmio->ctx, DAGU_GPU_KGSL_BASE + A6XX_REG_TPL1_NC_MODE_CNTL, DAGU_A650_TPL1_NC_VAL);
    mmio->write32(mmio->ctx, DAGU_GPU_KGSL_BASE + A6XX_REG_SP_NC_MODE_CNTL,   DAGU_A650_SP_NC_VAL);
    mmio->write32(mmio->ctx, DAGU_GPU_KGSL_BASE + A6XX_REG_UCHE_MODE_CNTL,    DAGU_A650_UCHE_MODE_VAL);
    mmio->write32(mmio->ctx, DAGU_GPU_KGSL_BASE + A6XX_REG_RBBM_NC_MODE_CNTL, DAGU_A650_RBBM_NC_VAL);
    local.ubwc4_programmed = 1U;

    if (out) *out = local;
    return (local.llcc_gpu_active && local.llcc_htw_active && local.ubwc4_programmed) ? 0 : -3;
}

#ifdef __cplusplus
}
#endif

#endif /* DAGU_GPU_ADRENO650_H */

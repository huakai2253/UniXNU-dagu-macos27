// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure-C SM8250 (Kona) GCC QUPv3 / PCIe0 & GPU_CC Clock/GDSC Keep-Alive Driver
 * for Xiaomi Pad 5 Pro 12.4 (dagu / 22081281AC).
 *
 * Every single CBCR halt offset, APCS branch-vote bit, and GDSCR offset below is verified
 * directly against Linux mainline torvalds/linux:
 *   - drivers/clk/qcom/gcc-sm8250.c
 *   - drivers/clk/qcom/gpucc-sm8250.c
 *   - arch/arm64/boot/dts/qcom/sm8250.dtsi
 *
 * Prevents bus hangs when XNU accesses QUPv3 SE1/SE3/SE4/SE5/SE9/SE11, PCIe0, or Adreno 650
 * after UEFI hands off to DarwinBoot/XNU.
 */
#ifndef DAGU_CLOCK_SM8250_H
#define DAGU_CLOCK_SM8250_H

#include <stdint.h>
#include <stddef.h>
#include "DaguTlmmSm8250.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Standard Qualcomm CBCR & GDSCR control/status bits */
#define QCOM_CBCR_CLK_ENABLE        (1U << 0)
#define QCOM_CBCR_CLK_OFF           (1U << 31)
#define QCOM_GDSCR_SW_COLLAPSE      (1U << 0)
#define QCOM_GDSCR_PWR_ON           (1U << 31)

/* ---- GCC (0x00100000) APCS Vote Registers & CBCR Halt Offsets ---- */
#define GCC_APCS_VOTE_0             0x52000U
#define GCC_APCS_VOTE_1             0x52008U
#define GCC_APCS_VOTE_2             0x52010U

/* QUPv3 Wrap 0 (SE0 BQ27Z561 Slave, SE1 CS35L41, SE2 Nanosic, SE3 CS35L41, SE4 Himax SPI, SE5 QCA6390 BT) */
#define GCC_VOTE1_QUPV3_W0_M_AHB    (1U << 6)
#define GCC_VOTE1_QUPV3_W0_S_AHB    (1U << 7)
#define GCC_VOTE1_QUPV3_W0_CORE     (1U << 8)
#define GCC_VOTE1_QUPV3_W0_CORE_2X  (1U << 9)
#define GCC_VOTE1_QUPV3_W0_S0       (1U << 10)
#define GCC_VOTE1_QUPV3_W0_S1       (1U << 11)
#define GCC_VOTE1_QUPV3_W0_S2       (1U << 12)
#define GCC_VOTE1_QUPV3_W0_S3       (1U << 13)
#define GCC_VOTE1_QUPV3_W0_S4       (1U << 14)
#define GCC_VOTE1_QUPV3_W0_S5       (1U << 15)

#define GCC_HALT_QUPV3_W0_M_AHB     0x17004U
#define GCC_HALT_QUPV3_W0_S_AHB     0x17008U
#define GCC_HALT_QUPV3_W0_CORE      0x23000U
#define GCC_HALT_QUPV3_W0_CORE_2X   0x23008U
#define GCC_HALT_QUPV3_W0_S0        0x1700CU
#define GCC_HALT_QUPV3_W0_S1        0x1713CU
#define GCC_HALT_QUPV3_W0_S2        0x1726CU
#define GCC_HALT_QUPV3_W0_S3        0x1739CU
#define GCC_HALT_QUPV3_W0_S4        0x174CCU
#define GCC_HALT_QUPV3_W0_S5        0x175FCU

/* QUPv3 Wrap 1 (SE9 KTZ8866B = S1, SE11 KTZ8866A = S3, SE13 BQ27Z561 Master = S5) */
#define GCC_VOTE1_QUPV3_W1_CORE_2X  (1U << 18)
#define GCC_VOTE1_QUPV3_W1_CORE     (1U << 19)
#define GCC_VOTE1_QUPV3_W1_M_AHB    (1U << 20)
#define GCC_VOTE1_QUPV3_W1_S_AHB    (1U << 21)
#define GCC_VOTE1_QUPV3_W1_S1       (1U << 23)
#define GCC_VOTE1_QUPV3_W1_S3       (1U << 25)
#define GCC_VOTE1_QUPV3_W1_S5       (1U << 27)

#define GCC_HALT_QUPV3_W1_M_AHB     0x18004U
#define GCC_HALT_QUPV3_W1_S_AHB     0x18008U
#define GCC_HALT_QUPV3_W1_CORE      0x23138U
#define GCC_HALT_QUPV3_W1_CORE_2X   0x23140U
#define GCC_HALT_QUPV3_W1_S1        0x1813CU
#define GCC_HALT_QUPV3_W1_S3        0x1839CU
#define GCC_HALT_QUPV3_W1_S5        0x185FCU

/* QUPv3 Wrap 2 (SE17 = S3 Parade PS5169 USB-C Redriver) via GCC_APCS_VOTE_2 (0x52010) */
#define GCC_VOTE2_QUPV3_W2_CORE     (1U << 0)
#define GCC_VOTE2_QUPV3_W2_S_AHB    (1U << 1)
#define GCC_VOTE2_QUPV3_W2_M_AHB    (1U << 2)
#define GCC_VOTE2_QUPV3_W2_CORE_2X  (1U << 3)
#define GCC_VOTE2_QUPV3_W2_S3       (1U << 7)

#define GCC_HALT_QUPV3_W2_M_AHB     0x1E004U
#define GCC_HALT_QUPV3_W2_S_AHB     0x1E008U
#define GCC_HALT_QUPV3_W2_CORE      0x23270U
#define GCC_HALT_QUPV3_W2_CORE_2X   0x23278U
#define GCC_HALT_QUPV3_W2_S3        0x1E39CU

/* USB 3.0 Primary (dwc3@a600000) GDSC & CBCRs (verified against Linux gcc-sm8250.c) */
#define GCC_USB30_PRIM_GDSCR        0x0F004U
#define GCC_USB30_PRIM_MASTER_CBCR  0x0F010U
#define GCC_USB30_PRIM_SLEEP_CBCR   0x0F018U
#define GCC_USB30_PRIM_UTMI_CBCR    0x0F01CU
#define GCC_CFG_NOC_USB3_PRIM_CBCR  0x0F07CU
#define GCC_AGGRE_USB3_PRIM_CBCR    0x0F080U

/* PCIe0 (QCA6390 Wi-Fi 6) */
#define GCC_VOTE1_PCIE0_SLV_AXI     (1U << 0)
#define GCC_VOTE1_PCIE0_MSTR_AXI    (1U << 1)
#define GCC_VOTE1_PCIE0_CFG_AHB     (1U << 2)
#define GCC_VOTE1_PCIE0_AUX         (1U << 3)
#define GCC_VOTE1_PCIE0_PIPE        (1U << 4)
#define GCC_VOTE1_PCIE0_SLV_Q2A     (1U << 5)

#define GCC_HALT_PCIE0_SLV_Q2A      0x6B010U
#define GCC_HALT_PCIE0_SLV_AXI      0x6B014U
#define GCC_HALT_PCIE0_MSTR_AXI     0x6B01CU
#define GCC_HALT_PCIE0_CFG_AHB      0x6B024U
#define GCC_HALT_PCIE0_AUX          0x6B028U
#define GCC_HALT_PCIE0_PIPE         0x6B02CU

/* GCC GPU bridge clocks */
#define GCC_GPU_MEMNOC_GFX_CBCR     0x7100CU
#define GCC_GPU_SNOC_DVM_GFX_CBCR   0x71018U

/* ---- GPU_CC (0x03D90000) GDSCRs & CBCRs ---- */
#define GPUCC_CXO_AON_CBCR          0x1004U
#define GPUCC_GX_GDSCR              0x100CU
#define GPUCC_GX_GMU_CBCR           0x1064U
#define GPUCC_CX_GDSCR              0x106CU
#define GPUCC_AHB_CBCR              0x1078U
#define GPUCC_CRC_AHB_CBCR          0x107CU
#define GPUCC_CX_APB_CBCR           0x1088U
#define GPUCC_CX_SNOC_DVM_CBCR      0x108CU
#define GPUCC_CX_GMU_CBCR           0x1098U
#define GPUCC_CXO_CBCR              0x109CU
#define GPUCC_HLOS1_VOTE_SMMU_CBCR  0x5000U

#define DAGU_CLK_POLL_LIMIT         500U

typedef struct dagu_clk_audit {
    uint8_t wrap0_online;
    uint8_t wrap1_online;
    uint8_t wrap2_online;
    uint8_t usb30_online;
    uint8_t pcie0_online;
    uint8_t gpu_cx_online;
    uint8_t gpu_gx_online;
    uint32_t enabled_count;
    uint32_t failed_count;
} dagu_clk_audit_t;

static inline int
dagu_clk_wait_unhalted(const dagu_mmio_ops_t *mmio, uint64_t halt_phys)
{
    for (uint32_t i = 0; i < DAGU_CLK_POLL_LIMIT; i++) {
        uint32_t v = mmio->read32(mmio->ctx, halt_phys);
        if ((v & QCOM_CBCR_CLK_OFF) == 0U) return 0;
        if (mmio->delay_us) mmio->delay_us(mmio->ctx, 5U);
    }
    return -1;
}

static inline int
dagu_clk_enable_branch(const dagu_mmio_ops_t *mmio, uint64_t cbcr_phys)
{
    if (!mmio || !mmio->read32 || !mmio->write32) return -1;
    uint32_t v = mmio->read32(mmio->ctx, cbcr_phys);
    if ((v & QCOM_CBCR_CLK_ENABLE) == 0U) {
        mmio->write32(mmio->ctx, cbcr_phys, v | QCOM_CBCR_CLK_ENABLE);
    }
    return dagu_clk_wait_unhalted(mmio, cbcr_phys);
}

static inline int
dagu_clk_vote_gcc_reg(const dagu_mmio_ops_t *mmio, uint32_t vote_reg_off,
                      uint32_t vote_mask, const uint32_t *halt_regs, size_t count)
{
    if (!mmio || !mmio->read32 || !mmio->write32) return -1;
    uint64_t vote_phys = DAGU_GCC_BASE + vote_reg_off;
    uint32_t v = mmio->read32(mmio->ctx, vote_phys);
    mmio->write32(mmio->ctx, vote_phys, v | vote_mask);

    int errs = 0;
    for (size_t i = 0; i < count; i++) {
        if (dagu_clk_wait_unhalted(mmio, DAGU_GCC_BASE + halt_regs[i]) != 0) errs++;
    }
    return errs ? -2 : 0;
}

static inline int
dagu_clk_vote_gcc1(const dagu_mmio_ops_t *mmio, uint32_t vote_mask, const uint32_t *halt_regs, size_t count)
{
    return dagu_clk_vote_gcc_reg(mmio, GCC_APCS_VOTE_1, vote_mask, halt_regs, count);
}

static inline int
dagu_clk_vote_gcc2(const dagu_mmio_ops_t *mmio, uint32_t vote_mask, const uint32_t *halt_regs, size_t count)
{
    return dagu_clk_vote_gcc_reg(mmio, GCC_APCS_VOTE_2, vote_mask, halt_regs, count);
}

static inline int
dagu_clk_enable_gdsc(const dagu_mmio_ops_t *mmio, uint64_t gdscr_phys)
{
    if (!mmio || !mmio->read32 || !mmio->write32) return -1;
    uint32_t v = mmio->read32(mmio->ctx, gdscr_phys);
    if (v & QCOM_GDSCR_SW_COLLAPSE) {
        mmio->write32(mmio->ctx, gdscr_phys, v & ~QCOM_GDSCR_SW_COLLAPSE);
    }
    for (uint32_t i = 0; i < DAGU_CLK_POLL_LIMIT; i++) {
        if (mmio->read32(mmio->ctx, gdscr_phys) & QCOM_GDSCR_PWR_ON) return 0;
        if (mmio->delay_us) mmio->delay_us(mmio->ctx, 10U);
    }
    return -1;
}

/* Keep alive all QUPv3 Wrap0 clocks used by dagu (SE0 BQ27Z561 Slave, SE1/SE3 CS35L41, SE2 Nanosic803, SE4 HX83121 SPI, SE5 BT UART) */
static inline int
dagu_clk_enable_qupv3_wrap0(const dagu_mmio_ops_t *mmio)
{
    static const uint32_t kHalts[] = {
        GCC_HALT_QUPV3_W0_M_AHB, GCC_HALT_QUPV3_W0_S_AHB,
        GCC_HALT_QUPV3_W0_CORE,  GCC_HALT_QUPV3_W0_CORE_2X,
        GCC_HALT_QUPV3_W0_S0,    GCC_HALT_QUPV3_W0_S1,
        GCC_HALT_QUPV3_W0_S2,    GCC_HALT_QUPV3_W0_S3,
        GCC_HALT_QUPV3_W0_S4,    GCC_HALT_QUPV3_W0_S5,
    };
    uint32_t mask = GCC_VOTE1_QUPV3_W0_M_AHB | GCC_VOTE1_QUPV3_W0_S_AHB |
                    GCC_VOTE1_QUPV3_W0_CORE  | GCC_VOTE1_QUPV3_W0_CORE_2X |
                    GCC_VOTE1_QUPV3_W0_S0    | GCC_VOTE1_QUPV3_W0_S1 |
                    GCC_VOTE1_QUPV3_W0_S2    | GCC_VOTE1_QUPV3_W0_S3 |
                    GCC_VOTE1_QUPV3_W0_S4    | GCC_VOTE1_QUPV3_W0_S5;
    return dagu_clk_vote_gcc1(mmio, mask, kHalts, sizeof(kHalts) / sizeof(kHalts[0]));
}

/* Keep alive all QUPv3 Wrap1 clocks used by dagu (SE9 KTZ8866B, SE11 KTZ8866A, SE13 BQ27Z561 Master) */
static inline int
dagu_clk_enable_qupv3_wrap1(const dagu_mmio_ops_t *mmio)
{
    static const uint32_t kHalts[] = {
        GCC_HALT_QUPV3_W1_M_AHB, GCC_HALT_QUPV3_W1_S_AHB,
        GCC_HALT_QUPV3_W1_CORE,  GCC_HALT_QUPV3_W1_CORE_2X,
        GCC_HALT_QUPV3_W1_S1,    GCC_HALT_QUPV3_W1_S3,
        GCC_HALT_QUPV3_W1_S5,
    };
    uint32_t mask = GCC_VOTE1_QUPV3_W1_M_AHB | GCC_VOTE1_QUPV3_W1_S_AHB |
                    GCC_VOTE1_QUPV3_W1_CORE  | GCC_VOTE1_QUPV3_W1_CORE_2X |
                    GCC_VOTE1_QUPV3_W1_S1    | GCC_VOTE1_QUPV3_W1_S3 |
                    GCC_VOTE1_QUPV3_W1_S5;
    return dagu_clk_vote_gcc1(mmio, mask, kHalts, sizeof(kHalts) / sizeof(kHalts[0]));
}

/* Keep alive QUPv3 Wrap2 clocks used by dagu (SE17 = S3 Parade PS5169 USB-C Redriver) */
static inline int
dagu_clk_enable_qupv3_wrap2(const dagu_mmio_ops_t *mmio)
{
    static const uint32_t kHalts[] = {
        GCC_HALT_QUPV3_W2_M_AHB, GCC_HALT_QUPV3_W2_S_AHB,
        GCC_HALT_QUPV3_W2_CORE,  GCC_HALT_QUPV3_W2_CORE_2X,
        GCC_HALT_QUPV3_W2_S3,
    };
    uint32_t mask = GCC_VOTE2_QUPV3_W2_M_AHB | GCC_VOTE2_QUPV3_W2_S_AHB |
                    GCC_VOTE2_QUPV3_W2_CORE  | GCC_VOTE2_QUPV3_W2_CORE_2X |
                    GCC_VOTE2_QUPV3_W2_S3;
    return dagu_clk_vote_gcc2(mmio, mask, kHalts, sizeof(kHalts) / sizeof(kHalts[0]));
}

/* Power USB30 Primary GDSC and enable all DWC3 Host/xHCI clocks */
static inline int
dagu_clk_enable_usb30_prim(const dagu_mmio_ops_t *mmio)
{
    static const uint32_t kUsbClks[] = {
        GCC_CFG_NOC_USB3_PRIM_CBCR,
        GCC_AGGRE_USB3_PRIM_CBCR,
        GCC_USB30_PRIM_MASTER_CBCR,
        GCC_USB30_PRIM_SLEEP_CBCR,
        GCC_USB30_PRIM_UTMI_CBCR,
    };
    if (dagu_clk_enable_gdsc(mmio, DAGU_GCC_BASE + GCC_USB30_PRIM_GDSCR) != 0) return -1;
    for (size_t i = 0; i < sizeof(kUsbClks) / sizeof(kUsbClks[0]); i++) {
        if (dagu_clk_enable_branch(mmio, DAGU_GCC_BASE + kUsbClks[i]) != 0) return -2;
    }
    return 0;
}

/* Enable SM8250 PCIe0 clocks for QCA6390 Wi-Fi 6 */
static inline int
dagu_clk_enable_pcie0(const dagu_mmio_ops_t *mmio)
{
    static const uint32_t kHalts[] = {
        GCC_HALT_PCIE0_SLV_Q2A, GCC_HALT_PCIE0_SLV_AXI, GCC_HALT_PCIE0_MSTR_AXI,
        GCC_HALT_PCIE0_CFG_AHB, GCC_HALT_PCIE0_AUX,     GCC_HALT_PCIE0_PIPE,
    };
    uint32_t mask = GCC_VOTE1_PCIE0_SLV_Q2A | GCC_VOTE1_PCIE0_SLV_AXI | GCC_VOTE1_PCIE0_MSTR_AXI |
                    GCC_VOTE1_PCIE0_CFG_AHB | GCC_VOTE1_PCIE0_AUX     | GCC_VOTE1_PCIE0_PIPE;
    return dagu_clk_vote_gcc1(mmio, mask, kHalts, sizeof(kHalts) / sizeof(kHalts[0]));
}

/* Power CX GDSC and enable all Adreno 650 / GMU / SMMU clocks before A650GmuColdStart */
static inline int
dagu_clk_enable_gpu_cx(const dagu_mmio_ops_t *mmio)
{
    static const uint32_t kGpuClks[] = {
        GPUCC_CXO_AON_CBCR, GPUCC_AHB_CBCR, GPUCC_CRC_AHB_CBCR,
        GPUCC_CX_APB_CBCR,  GPUCC_CX_SNOC_DVM_CBCR, GPUCC_CX_GMU_CBCR,
        GPUCC_CXO_CBCR,     GPUCC_HLOS1_VOTE_SMMU_CBCR,
    };
    if (dagu_clk_enable_branch(mmio, DAGU_GCC_BASE + GCC_GPU_MEMNOC_GFX_CBCR) != 0) return -1;
    if (dagu_clk_enable_branch(mmio, DAGU_GCC_BASE + GCC_GPU_SNOC_DVM_GFX_CBCR) != 0) return -2;
    if (dagu_clk_enable_gdsc(mmio, DAGU_GPU_CC_BASE + GPUCC_CX_GDSCR) != 0) return -3;
    for (size_t i = 0; i < sizeof(kGpuClks) / sizeof(kGpuClks[0]); i++) {
        if (dagu_clk_enable_branch(mmio, DAGU_GPU_CC_BASE + kGpuClks[i]) != 0) return -4;
    }
    return 0;
}

/* Power GX GDSC and enable GX GMU clock */
static inline int
dagu_clk_enable_gpu_gx(const dagu_mmio_ops_t *mmio)
{
    if (dagu_clk_enable_gdsc(mmio, DAGU_GPU_CC_BASE + GPUCC_GX_GDSCR) != 0) return -1;
    if (dagu_clk_enable_branch(mmio, DAGU_GPU_CC_BASE + GPUCC_GX_GMU_CBCR) != 0) return -2;
    return 0;
}

/* Bring up QUPv3 Wrap0 + Wrap1 + Wrap2 keep-alive clocks in one call and report audit summary */
static inline int
dagu_clk_keepalive_qupv3_all(const dagu_mmio_ops_t *mmio, dagu_clk_audit_t *audit)
{
    if (!audit) return -1;
    audit->wrap0_online = (dagu_clk_enable_qupv3_wrap0(mmio) == 0) ? 1U : 0U;
    audit->wrap1_online = (dagu_clk_enable_qupv3_wrap1(mmio) == 0) ? 1U : 0U;
    audit->wrap2_online = (dagu_clk_enable_qupv3_wrap2(mmio) == 0) ? 1U : 0U;
    if (audit->wrap0_online) audit->enabled_count++; else audit->failed_count++;
    if (audit->wrap1_online) audit->enabled_count++; else audit->failed_count++;
    if (audit->wrap2_online) audit->enabled_count++; else audit->failed_count++;
    return (audit->wrap0_online && audit->wrap1_online && audit->wrap2_online) ? 0 : -2;
}

#ifdef __cplusplus
}
#endif

#endif /* DAGU_CLOCK_SM8250_H */

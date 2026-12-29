// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure-C Qualcomm SM8250 TrustZone SCM (Secure Channel Manager) PAS Firmware Auth Layer
 * for Xiaomi Pad 5 Pro 12.4 (dagu / 22081281AC).
 *
 * Verified against Linux mainline drivers/firmware/qcom/qcom_scm.h, qcom_scm-smc.c
 * (__scm_smc_do_quirk), and yzddmr6/onepluspad-2pro-macos drivers/common/scm/Sm8750Scm.c:
 *   - ARM64 SMCCC Fast Call, SMC64, Owner=SiP (0xC2000000 | (svc << 8) | cmd)
 *   - QCOM_SCM_INTERRUPTED (x0 == 1) continuation protocol:
 *       re-issue smc #0 with x0 = 1 (QCOM_SCM_INTERRUPTED) and x6 = returned x6,
 *       keeping x1..x5 (arginfo and arguments) untouched!
 *   - QCOM_SCM_SVC_PIL = 0x02:
 *       0x01 = PAS_INIT_IMAGE   (pas_id, mdt_phys)         -> checks x0 == 0 && x1 == 0
 *       0x02 = PAS_MEM_SETUP    (pas_id, mem_phys, size)   -> checks x0 == 0 && x1 == 0
 *       0x05 = PAS_AUTH_RESET   (pas_id)                   -> checks x0 == 0 && x1 == 0
 *       0x06 = PAS_SHUTDOWN     (pas_id)                   -> checks x0 == 0 && x1 == 0
 *       0x07 = PAS_IS_SUPPORTED (pas_id)                   -> x0 == 0, x1 != 0 means supported
 *   - SM8250 PAS peripheral IDs: ADSP=1, SLPI=12, GPU_ZAP=13 (a650_zap), CDSP=18.
 *
 * Uses injectable transport callback for host unit tests and real `smc #0` on __aarch64__.
 * Zero XNU kernel dependencies: builds identically in XNU IOKit and host tests.
 */
#ifndef DAGU_SCM_SM8250_H
#define DAGU_SCM_SM8250_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ARM SMCCC 1.1 Qualcomm SiP SMC64 base */
#define QCOM_SCM_SMC64_SIP_BASE       0xC2000000U
#define QCOM_SCM_SVC_PIL              0x02U
#define QCOM_SCM_PIL_PAS_INIT_IMAGE   0x01U
#define QCOM_SCM_PIL_PAS_MEM_SETUP    0x02U
#define QCOM_SCM_PIL_PAS_AUTH_RESET   0x05U
#define QCOM_SCM_PIL_PAS_SHUTDOWN     0x06U
#define QCOM_SCM_PIL_PAS_IS_SUPPORTED 0x07U

/* Qualcomm SM8250 Peripheral Authentication Service (PAS) IDs */
#define SM8250_PAS_ID_ADSP            1U
#define SM8250_PAS_ID_SLPI            12U
#define SM8250_PAS_ID_GPU_ZAP         13U   /* a650_zap.mdt/.b00.. */
#define SM8250_PAS_ID_CDSP            18U

/* Qualcomm SCM argument types (2 bits per arg in arginfo[15:4]) */
#define QCOM_SCM_VAL                  0U
#define QCOM_SCM_RO                   1U
#define QCOM_SCM_RW                   2U

/* Qualcomm SCM return codes */
#define QCOM_SCM_OK                   0
#define QCOM_SCM_INTERRUPTED          1
#define QCOM_SCM_V2_EBUSY             (-12)

typedef struct dagu_scm_res {
    int64_t  status;   /* x0 */
    uint64_t r1;       /* x1 (result[0]: PAS error or PAS_IS_SUPPORTED flag) */
    uint64_t r2;       /* x2 */
    uint64_t r3;       /* x3 */
    uint64_t r6;       /* x6 (Qualcomm INTERRUPTED session handle) */
} dagu_scm_res_t;

typedef int (*dagu_scm_invoke_fn_t)(void *ctx, uint64_t x0_in, uint64_t arginfo,
                                    uint64_t a0, uint64_t a1, uint64_t a2, uint64_t x6_in,
                                    dagu_scm_res_t *out);

typedef struct dagu_scm_transport {
    void                 *ctx;
    dagu_scm_invoke_fn_t  invoke;
    void                (*delay_us)(void *ctx, uint32_t us);
} dagu_scm_transport_t;

static inline uint32_t
dagu_scm_fn_id(uint8_t svc_id, uint8_t cmd_id)
{
    return QCOM_SCM_SMC64_SIP_BASE | ((uint32_t)svc_id << 8) | (uint32_t)cmd_id;
}

static inline uint32_t
dagu_scm_arginfo3(uint32_t nargs, uint32_t t0, uint32_t t1, uint32_t t2)
{
    return (nargs & 0xFU) | ((t0 & 3U) << 4) | ((t1 & 3U) << 6) | ((t2 & 3U) << 8);
}

/* Native ARM64 EL1 -> EL3 SMC64 invocation preserving x6 session handle (Linux __scm_smc_do_quirk) */
static inline int
dagu_scm_native_smc(void *ctx, uint64_t x0_in, uint64_t arginfo,
                    uint64_t a0, uint64_t a1, uint64_t a2, uint64_t x6_in,
                    dagu_scm_res_t *out)
{
    (void)ctx;
    if (!out) return -1;
#if defined(__aarch64__)
    register uint64_t x0 __asm__("x0") = x0_in;
    register uint64_t x1 __asm__("x1") = arginfo;
    register uint64_t x2 __asm__("x2") = a0;
    register uint64_t x3 __asm__("x3") = a1;
    register uint64_t x4 __asm__("x4") = a2;
    register uint64_t x5 __asm__("x5") = 0ULL;
    register uint64_t x6 __asm__("x6") = x6_in;
    __asm__ volatile("smc #0"
                     : "+r"(x0), "+r"(x1), "+r"(x2), "+r"(x3), "+r"(x4), "+r"(x5), "+r"(x6)
                     :
                     : "x7", "x8", "x9", "x10", "x11", "x12", "x13",
                       "x14", "x15", "x16", "x17", "memory");
    out->status = (int64_t)x0;
    out->r1 = x1;
    out->r2 = x2;
    out->r3 = x3;
    out->r6 = x6;
    return 0;
#else
    (void)x0_in; (void)arginfo; (void)a0; (void)a1; (void)a2; (void)x6_in;
    out->status = -1;
    return -1;
#endif
}

/* Execute SMC64 call with exact Linux __scm_smc_do_quirk INTERRUPTED (x0=1, x6=res.r6) & V2_EBUSY retry */
static inline int
dagu_scm_call(const dagu_scm_transport_t *tr, uint8_t svc_id, uint8_t cmd_id,
              uint32_t arginfo, uint64_t a0, uint64_t a1, uint64_t a2, dagu_scm_res_t *out)
{
    dagu_scm_res_t local;
    dagu_scm_res_t *res = out ? out : &local;
    dagu_scm_invoke_fn_t fn = (tr && tr->invoke) ? tr->invoke : dagu_scm_native_smc;
    void *ctx = tr ? tr->ctx : NULL;
    uint64_t fn_id = dagu_scm_fn_id(svc_id, cmd_id);
    uint64_t cur_x0 = fn_id;
    uint64_t cur_x6 = 0ULL;

    for (uint32_t tries = 0; tries < 64U; tries++) {
        memset(res, 0, sizeof(*res));
        int rc = fn(ctx, cur_x0, arginfo, a0, a1, a2, cur_x6, res);
        if (rc != 0) return rc;
        if (res->status == QCOM_SCM_OK) return 0;
        if (res->status == QCOM_SCM_INTERRUPTED) {
            cur_x0 = QCOM_SCM_INTERRUPTED; /* Resume interrupted SMC with x0=1, x6=returned x6 */
            cur_x6 = res->r6;
            continue;
        }
        if (res->status == QCOM_SCM_V2_EBUSY) {
            cur_x0 = fn_id;
            cur_x6 = 0ULL;
            if (tr && tr->delay_us) tr->delay_us(ctx, 1000U);
            continue;
        }
        return (int)res->status;
    }
    return -16;
}

static inline int
dagu_scm_pas_is_supported(const dagu_scm_transport_t *tr, uint32_t pas_id, int *supported_out)
{
    dagu_scm_res_t res;
    int rc = dagu_scm_call(tr, QCOM_SCM_SVC_PIL, QCOM_SCM_PIL_PAS_IS_SUPPORTED,
                           dagu_scm_arginfo3(1U, QCOM_SCM_VAL, 0U, 0U),
                           pas_id, 0ULL, 0ULL, &res);
    if (rc != 0) return rc;
    if (supported_out) *supported_out = (res.r1 != 0ULL) ? 1 : 0;
    return 0;
}

static inline int
dagu_scm_pas_rc(uint64_t r1)
{
    if (r1 == 0ULL) return 0;
    int v = (int)(int64_t)r1;
    return (v != 0) ? v : -1;
}

/* PAS mutating calls check BOTH x0 (transport status) and x1 (res.result[0] TZ error code) */
static inline int
dagu_scm_pas_init_image(const dagu_scm_transport_t *tr, uint32_t pas_id, uint64_t mdt_phys)
{
    if (!mdt_phys) return -1;
    dagu_scm_res_t res;
    int rc = dagu_scm_call(tr, QCOM_SCM_SVC_PIL, QCOM_SCM_PIL_PAS_INIT_IMAGE,
                           dagu_scm_arginfo3(2U, QCOM_SCM_VAL, QCOM_SCM_RW, 0U),
                           pas_id, mdt_phys, 0ULL, &res);
    if (rc != 0) return rc;
    return dagu_scm_pas_rc(res.r1);
}

static inline int
dagu_scm_pas_mem_setup(const dagu_scm_transport_t *tr, uint32_t pas_id,
                       uint64_t mem_phys, uint64_t mem_size)
{
    if (!mem_phys || !mem_size) return -1;
    dagu_scm_res_t res;
    int rc = dagu_scm_call(tr, QCOM_SCM_SVC_PIL, QCOM_SCM_PIL_PAS_MEM_SETUP,
                           dagu_scm_arginfo3(3U, QCOM_SCM_VAL, QCOM_SCM_VAL, QCOM_SCM_VAL),
                           pas_id, mem_phys, mem_size, &res);
    if (rc != 0) return rc;
    return dagu_scm_pas_rc(res.r1);
}

static inline int
dagu_scm_pas_auth_and_reset(const dagu_scm_transport_t *tr, uint32_t pas_id)
{
    dagu_scm_res_t res;
    int rc = dagu_scm_call(tr, QCOM_SCM_SVC_PIL, QCOM_SCM_PIL_PAS_AUTH_RESET,
                           dagu_scm_arginfo3(1U, QCOM_SCM_VAL, 0U, 0U),
                           pas_id, 0ULL, 0ULL, &res);
    if (rc != 0) return rc;
    return dagu_scm_pas_rc(res.r1);
}

static inline int
dagu_scm_pas_shutdown(const dagu_scm_transport_t *tr, uint32_t pas_id)
{
    dagu_scm_res_t res;
    int rc = dagu_scm_call(tr, QCOM_SCM_SVC_PIL, QCOM_SCM_PIL_PAS_SHUTDOWN,
                           dagu_scm_arginfo3(1U, QCOM_SCM_VAL, 0U, 0U),
                           pas_id, 0ULL, 0ULL, &res);
    if (rc != 0) return rc;
    return dagu_scm_pas_rc(res.r1);
}

/* Complete TrustZone PAS authentication sequence (used for a650_zap PAS=13 and ADSP PAS=1) */
static inline int
dagu_scm_pas_boot_subsystem(const dagu_scm_transport_t *tr, uint32_t pas_id,
                            uint64_t mdt_phys, uint64_t mem_phys, uint64_t mem_size)
{
    int supported = 0;
    if (dagu_scm_pas_is_supported(tr, pas_id, &supported) != 0 || !supported) return -2;
    if (dagu_scm_pas_init_image(tr, pas_id, mdt_phys) != 0) return -3;
    if (dagu_scm_pas_mem_setup(tr, pas_id, mem_phys, mem_size) != 0) return -4;
    if (dagu_scm_pas_auth_and_reset(tr, pas_id) != 0) return -5;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* DAGU_SCM_SM8250_H */

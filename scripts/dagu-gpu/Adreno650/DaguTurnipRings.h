/* SPDX-License-Identifier: MIT */
/* Adreno 650 (A6XX / SM8250-AC) 4-ring preemptive Command Processor implementation
 * of TurnipMetal's kernel/GpuHardware.h GpuRings interface.
 *
 * Register map and preemption record layout follow Linux
 * drivers/gpu/drm/msm/registers/adreno/a6xx.xml and a6xx_preempt.c:
 *   - Ring 0 (Desktop): WindowServer render server; preempted only at job boundaries
 *     (CP_CONTEXT_SWITCH_CNTL level 0), with PatienceNs/TurnNs anti-starvation guard.
 *   - Rings 1..3: Application rings scheduled by fair GPU time (Linux DRM scheduler
 *     policy); preempted cleanly at draw/dispatch boundaries (level 1).
 *   - Pure A6XX PM4 Type 7 framing (CCU depth/color + UCHE invalidate on context switch,
 *     CP_INDIRECT_BUFFER, CP_EVENT_WRITE CACHE_FLUSH_TS | IRQ); zero A7XX BV registers.
 *
 * Compiles identically in XNU 12377 -mkernel and under GPU_HOST_TEST (ASan/UBSan). */
#ifndef DAGU_TURNIP_RINGS_H
#define DAGU_TURNIP_RINGS_H

#include "GpuHardware.h"
#include <stddef.h>
#include <stdint.h>

struct DaguA650RingIo {
    void *cookie;
    int (*write32)(void *cookie, uint32_t reg_dword, uint32_t value);
    int (*read32)(void *cookie, uint32_t reg_dword, uint32_t *value);
    int (*barrier)(void *cookie);
    /* Optional cache clean/invalidate hooks for non-coherent ring/memptrs/record memory. */
    int (*publish)(void *cookie, const volatile void *addr, size_t bytes);
    int (*acquire)(void *cookie, volatile void *addr, size_t bytes);
};

struct DaguA650RingBuffer {
    void    *cpu;
    uint64_t iova;
    size_t   bytes;
};

/* Adreno 650 (A6XX) register dword offsets (Linux a6xx.xml). */
enum DaguA650CpReg : uint32_t {
    DAGU_A650_CP_RB_BASE                                  = 0x0800U,
    DAGU_A650_CP_RB_BASE_HI                               = 0x0801U,
    DAGU_A650_CP_RB_CNTL                                  = 0x0802U,
    DAGU_A650_CP_RB_RPTR_ADDR                             = 0x0804U,
    DAGU_A650_CP_RB_RPTR_ADDR_HI                          = 0x0805U,
    DAGU_A650_CP_RB_RPTR                                  = 0x0806U,
    DAGU_A650_CP_RB_WPTR                                  = 0x0807U,
    DAGU_A650_CP_SCRATCH_2                                = 0x0885U,
    DAGU_A650_CP_CONTEXT_SWITCH_CNTL                      = 0x08abU,
    DAGU_A650_CP_CONTEXT_SWITCH_SMMU_INFO_LO              = 0x08acU,
    DAGU_A650_CP_CONTEXT_SWITCH_SMMU_INFO_HI              = 0x08adU,
    DAGU_A650_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_LO = 0x08aeU,
    DAGU_A650_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_HI = 0x08afU,
    DAGU_A650_CP_CONTEXT_SWITCH_PRIV_SECURE_RESTORE_LO    = 0x08b0U,
    DAGU_A650_CP_CONTEXT_SWITCH_PRIV_SECURE_RESTORE_HI    = 0x08b1U,
    DAGU_A650_CP_CONTEXT_SWITCH_NON_PRIV_RESTORE_LO       = 0x08b2U,
    DAGU_A650_CP_CONTEXT_SWITCH_NON_PRIV_RESTORE_HI       = 0x08b3U,
};

/* Adreno 650 (A6XX) PM4 Type 7 opcodes & events (adreno_pm4.xml). */
enum DaguA650Pm4 : uint32_t {
    DAGU_A650_PM4_CP_NOP             = 0x10U,
    DAGU_A650_PM4_CP_WAIT_FOR_IDLE   = 0x26U,
    DAGU_A650_PM4_CP_INDIRECT_BUFFER = 0x3fU,
    DAGU_A650_PM4_CP_EVENT_WRITE     = 0x46U,
    DAGU_A650_PM4_CP_SET_MARKER      = 0x65U,
    DAGU_A650_PM4_CP_YIELD           = 0x6bU,

    DAGU_A650_EVENT_CACHE_FLUSH_TS       = 0x04U,
    DAGU_A650_EVENT_CCU_INVALIDATE_DEPTH = 0x18U,
    DAGU_A650_EVENT_CCU_INVALIDATE_COLOR = 0x19U,
    DAGU_A650_EVENT_CACHE_INVALIDATE     = 0x31U,
    DAGU_A650_EVENT_IRQ_BIT              = (1U << 31),
};

/* Linux struct a6xx_preempt_record (drivers/gpu/drm/msm/adreno/a6xx_gpu.h). */
struct DaguA650PreemptRecord {
    uint32_t magic;
    uint32_t info;
    uint32_t data;
    uint32_t cntl;
    uint32_t rptr;
    uint32_t wptr;
    uint32_t _pad0;
    uint32_t _pad1;
    uint64_t rptr_addr;
    uint64_t rbase;
    uint64_t counter;
};

/* Linux struct a6xx_preempt_smmu_info. */
struct DaguA650PreemptSmmuInfo {
    uint32_t magic;
    uint32_t _reserved;
    uint64_t ttbr0;
    uint32_t context_idr;
    uint32_t _pad;
};

enum : uint32_t {
    DAGU_A650_PREEMPT_RECORD_MAGIC    = 0x27c4baadU,
    DAGU_A650_PREEMPT_SMMU_INFO_MAGIC = 0x3618cda3U,
    DAGU_A650_PREEMPT_RECORD_BYTES    = 4096U,
    DAGU_A650_MEMPTRS_RPTR_OFFSET     = 0U,
    DAGU_A650_MEMPTRS_FENCE_OFFSET    = 4U,
};

class DaguTurnipRings final : public GpuRings {
public:
    static constexpr uint64_t PatienceNs  = 100000000ULL;  /* 100 ms max desktop monopoly */
    static constexpr uint64_t TurnNs      =   2000000ULL;  /*   2 ms app anti-starvation quantum */
    static constexpr uint64_t AheadNs     =   4000000ULL;  /*   4 ms fair-share hysteresis */
    static constexpr uint64_t SwitchNs    = 5000000000ULL; /*   5 s stuck preemption timeout */

    /* Attach 4 hardware rings, 4 memptrs pages, 4 preemption records, and 1 SMMU info page. */
    IOReturn attach(const DaguA650RingIo &io,
                    const DaguA650RingBuffer rings[Count],
                    const DaguA650RingBuffer memptrs[Count],
                    const DaguA650RingBuffer records[Count],
                    const DaguA650RingBuffer &smmu_info,
                    uint64_t ttbr0, uint32_t asid);

    /* Reset all 4 rings empty and arm Desktop (ring 0) in CP registers before CP start. */
    IOReturn restart();
    /* Clear preemption record backing storage while the GPU is stopped for recovery. */
    void wipe();

    IOReturn submit(unsigned ring, uint32_t context, const GpuIb *ibs, unsigned count, uint32_t *seq) override;
    uint32_t completed(unsigned ring) const override;
    void look() override;
    unsigned current() const override { return __atomic_load_n(&current_, __ATOMIC_ACQUIRE); }
    void enter(unsigned ring, uint64_t used) override;
    uint64_t used(unsigned ring) const override { return __atomic_load_n(&used_[ring], __ATOMIC_RELAXED); }
    void stop() override;
    GpuTimes &switches() override { return times_; }

    uint32_t pendingCount(unsigned ring) const;
    bool failed() const { return __atomic_load_n(&failed_, __ATOMIC_ACQUIRE); }
    bool overdue(uint64_t now) const;
    uint32_t lastSubmitted(unsigned ring) const;

    /* Helper: encode A6XX PM4 Type 7 packet header with odd parity on opcode and count. */
    static uint32_t pm4Type7(uint32_t opcode, uint32_t count);

private:
    struct RingState {
        volatile uint32_t    *words       = nullptr;
        volatile uint32_t    *memptrs     = nullptr;
        DaguA650PreemptRecord *record     = nullptr;
        uint64_t              ring_iova   = 0;
        uint64_t              memptrs_iova = 0;
        uint64_t              record_iova = 0;
        uint32_t              ring_dwords = 0;
        uint32_t              cntl        = 0;
        uint32_t              wptr        = 0;
        uint32_t              published_wptr = 0;
        uint32_t              rptr_shadow = 0;
        uint32_t              last_seq    = 0;
        uint32_t              context     = 0;
        bool                  reset_ctx   = true;
    };

    DaguA650RingIo io_{};
    RingState      rings_[Count]{};
    DaguA650PreemptSmmuInfo *smmu_info_ = nullptr;
    uint64_t       smmu_info_iova_ = 0;
    uint64_t       ttbr0_ = 0;
    uint32_t       asid_ = 0;

    mutable GpuSpin lock_;
    GpuCall        *alarm_ = nullptr;
    uint64_t        alarm_at_ = 0;
    uint32_t        current_ = Desktop;
    uint32_t        next_ = Desktop;
    uint32_t        switching_ = 0;
    bool            attached_ = false;
    bool            stopped_ = false;
    bool            failed_ = false;
    uint64_t        asked_ = 0;
    uint64_t        waiting_ = 0;
    uint64_t        until_ = 0;
    uint64_t        used_[Count]{};
    uint64_t        least_ = 0;
    uint64_t        charged_ = 0;
    bool            working_ = false;
    GpuTimes        times_{};

    static uint32_t ilog2u(size_t v);
    static uint32_t oddParityBit(uint32_t v);
    static void     alarmCallback(void *self, void *);

    bool     busyLocked(unsigned ring) const;
    uint32_t completedRaw(unsigned ring) const;
    uint32_t freeDwordsLocked(unsigned ring) const;
    void     emitWordLocked(RingState &r, uint32_t w);
    void     chargeLocked(uint64_t now);
    unsigned pickNextRingLocked(uint64_t now, uint64_t *again);
    IOReturn pushWptrLocked(unsigned ring);
    IOReturn beginSwitchLocked(unsigned to);
    bool     finishSwitchLocked();
};

#endif

/* SPDX-License-Identifier: MIT */
/* Real Adreno 650 (A6XX) Command Processor hardware model for TurnipMetal's official
 * tests/kernel/gpu-device.cpp and sparse-memory.cpp contract suites.
 *
 * Instead of FakeRings, this machine drives our real DaguTurnipRings (4 hardware rings,
 * A6XX PM4 Type 7 packets, CP_RB_BASE/CNTL/RPTR_ADDR/WPTR, and CP_CONTEXT_SWITCH_CNTL
 * preemption records) through actual mapped SMMU memory! */
#ifndef GPU_MACHINE_H
#define GPU_MACHINE_H

#include "GpuModel.h"
#include "DaguTurnipRings.h"

class Machine : public GpuModel {
    static constexpr size_t kRingBytes    = 32U * 1024U;
    static constexpr size_t kRingDwords   = kRingBytes / 4U;
    static constexpr uint64_t kKernelBase = 0x01000000ULL;

    struct ModelRingHw {
        uint64_t rbase     = 0;
        uint64_t rptr_addr = 0;
        uint32_t cntl      = 0;
        uint32_t rptr      = 0;
        uint32_t wptr      = 0;
        bool     hung      = false;
    };

    GpuMemory ring_mem_[GpuRings::Count];
    GpuRange  ring_range_[GpuRings::Count];
    GpuMemory memptrs_mem_[GpuRings::Count];
    GpuRange  memptrs_range_[GpuRings::Count];
    GpuMemory record_mem_[GpuRings::Count];
    GpuRange  record_range_[GpuRings::Count];
    GpuMemory smmu_info_mem_;
    GpuRange  smmu_info_range_;

    uint32_t active_ring_ = GpuRings::Desktop;
    uint32_t regs_[0x1000]{};
    ModelRingHw hw_[GpuRings::Count]{};
    Progress progress_[GpuRings::Count]{};

    static Machine *self(void *c) { return static_cast<Machine *>(c); }

    int findRingByRecordIova(uint64_t rec_iova) const
    {
        for (unsigned r = 0; r < GpuRings::Count; ++r) {
            if (record_range_[r].iova == rec_iova) return static_cast<int>(r);
        }
        return -1;
    }

    int mmioWrite32(uint32_t reg, uint32_t val)
    {
        if (reg < 0x1000U) regs_[reg] = val;
        if (reg == DAGU_A650_CP_RB_WPTR) {
            hw_[active_ring_].wptr = val % kRingDwords;
        } else if (reg == DAGU_A650_CP_RB_RPTR) {
            hw_[active_ring_].rptr = val % kRingDwords;
        } else if (reg == DAGU_A650_CP_RB_BASE_HI) {
            const uint64_t base = static_cast<uint64_t>(regs_[DAGU_A650_CP_RB_BASE]) |
                                  (static_cast<uint64_t>(val) << 32);
            for (unsigned r = 0; r < GpuRings::Count; ++r) {
                if (ring_range_[r].iova == base) {
                    active_ring_ = r;
                    hw_[r].rbase = base;
                    hw_[r].cntl = regs_[DAGU_A650_CP_RB_CNTL];
                    break;
                }
            }
        } else if (reg == DAGU_A650_CP_RB_RPTR_ADDR_HI) {
            hw_[active_ring_].rptr_addr = static_cast<uint64_t>(regs_[DAGU_A650_CP_RB_RPTR_ADDR]) |
                                          (static_cast<uint64_t>(val) << 32);
        } else if (reg == DAGU_A650_CP_CONTEXT_SWITCH_CNTL && (val & 1U)) {
            /* Emulate Adreno 650 CP preemption switch (level 0 = Desktop job boundary, level 1 = immediate). */
            const uint64_t dst_rec_iova =
                static_cast<uint64_t>(regs_[DAGU_A650_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_LO]) |
                (static_cast<uint64_t>(regs_[DAGU_A650_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_HI]) << 32);
            const int target = findRingByRecordIova(dst_rec_iova);
            if (target >= 0 && !hw_[active_ring_].hung) {
                /* Save outgoing ring record */
                auto *src_rec = static_cast<DaguA650PreemptRecord *>(record_mem_[active_ring_].mapping());
                src_rec->rptr = hw_[active_ring_].rptr;
                src_rec->wptr = hw_[active_ring_].wptr;
                /* Restore incoming ring record */
                auto *dst_rec = static_cast<DaguA650PreemptRecord *>(record_mem_[target].mapping());
                CHECK(dst_rec->magic == DAGU_A650_PREEMPT_RECORD_MAGIC);
                active_ring_ = static_cast<uint32_t>(target);
                hw_[active_ring_].rbase = dst_rec->rbase;
                hw_[active_ring_].rptr_addr = dst_rec->rptr_addr;
                hw_[active_ring_].rptr = dst_rec->rptr % kRingDwords;
                hw_[active_ring_].wptr = dst_rec->wptr % kRingDwords;
                regs_[DAGU_A650_CP_CONTEXT_SWITCH_CNTL] = val & ~1U; /* switch completed */
            }
        }
        return 0;
    }

    int mmioRead32(uint32_t reg, uint32_t *out) const
    {
        if (!out) return -1;
        *out = (reg < 0x1000U) ? regs_[reg] : 0U;
        return 0;
    }

    void allocKernelBuf(GpuMemory &mem, GpuRange &range, uint64_t iova, size_t bytes, unsigned perms)
    {
        CHECK(!mem.allocate(bytes, 36, true));
        CHECK(!space.reserveAt(&range, iova, bytes));
        CHECK(!space.map(&range, mem, {perms, false}));
    }

public:
    DaguTurnipRings rings;

    Machine()
    {
        CHECK(!space.prepare({39, 36, UINT64_C(1) << 39, UINT64_C(1) << 29, UINT64_C(1) << 39}, &root_));
        CHECK(!space.attach({this, root_,
            [](void *c, uint64_t iova, uint64_t bytes) {
                if (self(c)->asleep || self(c)->recovering) return kIOReturnNotReady;
                for (uint64_t page = iova; page < iova + bytes; page += Page) self(c)->flushPage(page);
                return kIOReturnSuccess;
            },
            [](void *c) {
                if (self(c)->recovering) std::exchange(self(c)->recovering, nullptr)();
                return self(c)->asleep;
            },
            [](void *c) { self(c)->tlb_.clear(); return kIOReturnSuccess; },
            [](void *c) { self(c)->root_ = 0; },
            [](void *c, uint64_t physical) { return self(c)->discard(physical); }}));

        uint64_t next_iova = kKernelBase;
        DaguA650RingBuffer rbufs[GpuRings::Count]{};
        DaguA650RingBuffer mbufs[GpuRings::Count]{};
        DaguA650RingBuffer pbufs[GpuRings::Count]{};

        for (unsigned r = 0; r < GpuRings::Count; ++r) {
            next_iova = (next_iova + kRingBytes - 1U) & ~uint64_t(kRingBytes - 1U);
            allocKernelBuf(ring_mem_[r], ring_range_[r], next_iova, kRingBytes, ArmSmmu4KRead | ArmSmmu4KPrivileged);
            rbufs[r] = { ring_mem_[r].mapping(), next_iova, kRingBytes };
            next_iova += kRingBytes;

            allocKernelBuf(memptrs_mem_[r], memptrs_range_[r], next_iova, 4096U, ArmSmmu4KRead | ArmSmmu4KWrite | ArmSmmu4KPrivileged);
            mbufs[r] = { memptrs_mem_[r].mapping(), next_iova, 4096U };
            next_iova += 4096U;

            allocKernelBuf(record_mem_[r], record_range_[r], next_iova, 4096U, ArmSmmu4KRead | ArmSmmu4KWrite | ArmSmmu4KPrivileged);
            pbufs[r] = { record_mem_[r].mapping(), next_iova, 4096U };
            next_iova += 4096U;
        }
        allocKernelBuf(smmu_info_mem_, smmu_info_range_, next_iova, 4096U, ArmSmmu4KRead | ArmSmmu4KWrite | ArmSmmu4KPrivileged);
        const DaguA650RingBuffer sbuf = { smmu_info_mem_.mapping(), next_iova, 4096U };

        const DaguA650RingIo io = {
            this,
            [](void *c, uint32_t reg, uint32_t val) { return self(c)->mmioWrite32(reg, val); },
            [](void *c, uint32_t reg, uint32_t *out) { return self(c)->mmioRead32(reg, out); },
            [](void *) { return 0; },
            nullptr,
            nullptr,
        };
        CHECK(!rings.attach(io, rbufs, mbufs, pbufs, sbuf, root_, 1U));
    }

    uint32_t onRing(unsigned ring) const { return rings.pendingCount(ring); }

    bool step()
    {
        for (;;) {
            rings.look();
            const uint32_t r = active_ring_;
            ModelRingHw &hw = hw_[r];
            if (hw.hung || hw.rptr == hw.wptr) return false;

            const auto *ring_words = static_cast<const uint32_t *>(ring_mem_[r].mapping());
            const uint32_t hdr = ring_words[hw.rptr];
            CHECK((hdr >> 28) == 7U);
            const uint32_t opcode = (hdr >> 16) & 0x7fU;
            const uint32_t count = hdr & 0x7fffU;

            auto arg = [&](uint32_t idx) -> uint32_t {
                return ring_words[(hw.rptr + 1U + idx) % kRingDwords];
            };

            if (opcode == DAGU_A650_PM4_CP_INDIRECT_BUFFER) {
                CHECK(count == 3U);
                const uint64_t ib_iova = static_cast<uint64_t>(arg(0)) | (static_cast<uint64_t>(arg(1)) << 32);
                const uint32_t ib_dwords = arg(2);
                const Ran ran = runIb(ib_iova, ib_dwords, progress_[r]);
                if (ran == Ran::Hung) {
                    hw.hung = true;
                    return false;
                }
                if (ran == Ran::Paused) {
                    return false;
                }
            } else if (opcode == DAGU_A650_PM4_CP_EVENT_WRITE) {
                const uint32_t ev = arg(0) & 0xffU;
                if (ev == DAGU_A650_EVENT_CACHE_FLUSH_TS) {
                    CHECK(count == 4U);
                    const uint64_t fence_iova = static_cast<uint64_t>(arg(1)) | (static_cast<uint64_t>(arg(2)) << 32);
                    const uint32_t seq = arg(3);
                    store(fence_iova, seq);
                    hw.rptr = (hw.rptr + 1U + count) % kRingDwords;
                    /* Update RPTR shadow in memptrs */
                    store(hw.rptr_addr, hw.rptr);
                    return true;
                }
            }

            hw.rptr = (hw.rptr + 1U + count) % kRingDwords;
            store(hw.rptr_addr, hw.rptr);
        }
    }

    void restart()
    {
        for (Progress &p : progress_) p = {};
        for (ModelRingHw &h : hw_) { h.rptr = 0; h.wptr = 0; h.hung = false; }
        tlb_.clear();
        active_ring_ = GpuRings::Desktop;
        regs_[DAGU_A650_CP_CONTEXT_SWITCH_CNTL] = 0U;
        CHECK(!rings.restart());
    }

    void wipe() { rings.wipe(); }
};

#endif

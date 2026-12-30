/* SPDX-License-Identifier: MIT */
#include "DaguTurnipRings.h"
#include <string.h>

namespace {

constexpr size_t kMinRingBytes = 8192U;
constexpr size_t kMaxRingBytes = 1024U * 1024U;
constexpr uint32_t kRbBlockBytes = 32U;

static inline bool
isPowerOfTwo(size_t v)
{
    return v != 0 && (v & (v - 1U)) == 0;
}

} /* anonymous namespace */

uint32_t
DaguTurnipRings::ilog2u(size_t v)
{
    uint32_t n = 0;
    while (v > 1U) {
        v >>= 1U;
        ++n;
    }
    return n;
}

uint32_t
DaguTurnipRings::oddParityBit(uint32_t v)
{
    return static_cast<uint32_t>(__builtin_parity(v) ^ 1);
}

uint32_t
DaguTurnipRings::pm4Type7(uint32_t opcode, uint32_t count)
{
    const uint32_t op = opcode & 0x7fU;
    const uint32_t cnt = count & 0x7fffU;
    return (7U << 28) |
           (oddParityBit(op) << 23) |
           (op << 16) |
           (oddParityBit(cnt) << 15) |
           cnt;
}

void
DaguTurnipRings::alarmCallback(void *self, void *)
{
    auto *rings = static_cast<DaguTurnipRings *>(self);
    {
        GpuHeld<GpuSpin> held(rings->lock_);
        rings->alarm_at_ = 0;
    }
    rings->look();
}

IOReturn
DaguTurnipRings::attach(const DaguA650RingIo &io,
                        const DaguA650RingBuffer rings[Count],
                        const DaguA650RingBuffer memptrs[Count],
                        const DaguA650RingBuffer records[Count],
                        const DaguA650RingBuffer &smmu_info,
                        uint64_t ttbr0, uint32_t asid)
{
    if (!io.write32 || !io.read32 || !io.barrier || !smmu_info.cpu ||
        smmu_info.bytes < sizeof(DaguA650PreemptSmmuInfo) || (smmu_info.iova & 0xffULL)) {
        return kIOReturnBadArgument;
    }
    if (!lock_.init()) return kIOReturnNoMemory;
    if (!alarm_) {
        alarm_ = GpuCallAllocate(alarmCallback, this);
        if (!alarm_) return kIOReturnNoMemory;
    }

    for (unsigned r = 0; r < Count; ++r) {
        if (!rings[r].cpu || !isPowerOfTwo(rings[r].bytes) ||
            rings[r].bytes < kMinRingBytes || rings[r].bytes > kMaxRingBytes ||
            (rings[r].iova & (rings[r].bytes - 1U)) != 0) {
            return kIOReturnBadArgument;
        }
        if (!memptrs[r].cpu || memptrs[r].bytes < 64U || (memptrs[r].iova & 7ULL) != 0) {
            return kIOReturnBadArgument;
        }
        if (!records[r].cpu || records[r].bytes < DAGU_A650_PREEMPT_RECORD_BYTES ||
            (records[r].iova & 0xffULL) != 0) {
            return kIOReturnBadArgument;
        }
    }

    io_ = io;
    smmu_info_ = static_cast<DaguA650PreemptSmmuInfo *>(smmu_info.cpu);
    smmu_info_iova_ = smmu_info.iova;
    ttbr0_ = ttbr0;
    asid_ = asid;
    least_ = GpuNsToAbs(AheadNs);

    /* Populate A6XX SMMU preemption descriptor (same context bank/TTBR0 for all rings). */
    DaguA650PreemptSmmuInfo si{};
    si.magic = DAGU_A650_PREEMPT_SMMU_INFO_MAGIC;
    si.ttbr0 = ttbr0 | (static_cast<uint64_t>(asid & 0xffffU) << 48);
    si.context_idr = asid & 0xffffU;
    memcpy(smmu_info_, &si, sizeof(si));
    if (io_.publish) (void)io_.publish(io_.cookie, smmu_info_, sizeof(si));

    for (unsigned r = 0; r < Count; ++r) {
        RingState &st = rings_[r];
        st.words = static_cast<volatile uint32_t *>(rings[r].cpu);
        st.memptrs = static_cast<volatile uint32_t *>(memptrs[r].cpu);
        st.record = static_cast<DaguA650PreemptRecord *>(records[r].cpu);
        st.ring_iova = rings[r].iova;
        st.memptrs_iova = memptrs[r].iova;
        st.record_iova = records[r].iova;
        st.ring_dwords = static_cast<uint32_t>(rings[r].bytes / 4U);
        const uint32_t bufsz = ilog2u(rings[r].bytes / 8U);
        const uint32_t blksz = ilog2u(kRbBlockBytes / 4U);
        st.cntl = (bufsz & 0x3fU) | ((blksz & 0x3fU) << 8);
        /* Seed each ring with a distinct wrap-near sequence base so ring ownership is obvious in traces. */
        st.last_seq = (r << 30) | 0x3ffffffdu;
        st.wptr = 0;
        st.published_wptr = 0;
        st.rptr_shadow = 0;
        st.context = 0;
        st.reset_ctx = true;
        st.memptrs[0] = 0;
        st.memptrs[1] = st.last_seq;
        if (io_.publish) (void)io_.publish(io_.cookie, st.memptrs, 64U);
    }

    attached_ = true;
    return restart();
}

IOReturn
DaguTurnipRings::restart()
{
    GpuHeld<GpuSpin> held(lock_);
    if (!attached_) return kIOReturnNotReady;

    for (unsigned r = 0; r < Count; ++r) {
        RingState &st = rings_[r];
        st.wptr = 0;
        st.published_wptr = 0;
        st.rptr_shadow = 0;
        st.context = 0;
        st.reset_ctx = true;
        st.memptrs[0] = 0;
        st.memptrs[1] = st.last_seq;
        if (io_.publish) (void)io_.publish(io_.cookie, st.memptrs, 64U);

        DaguA650PreemptRecord rec{};
        rec.magic = DAGU_A650_PREEMPT_RECORD_MAGIC;
        rec.info = 0;
        rec.data = 0;
        rec.cntl = st.cntl;
        rec.rptr = 0;
        rec.wptr = 0;
        rec.rptr_addr = st.memptrs_iova + DAGU_A650_MEMPTRS_RPTR_OFFSET;
        rec.rbase = st.ring_iova;
        rec.counter = 0;
        memcpy(st.record, &rec, sizeof(rec));
        if (io_.publish) (void)io_.publish(io_.cookie, st.record, sizeof(rec));
    }

    /* Program Desktop (ring 0) as the active CP ring before releasing SQE. */
    const RingState &desk = rings_[Desktop];
    if (io_.write32(io_.cookie, DAGU_A650_CP_RB_CNTL, desk.cntl) ||
        io_.write32(io_.cookie, DAGU_A650_CP_RB_BASE, static_cast<uint32_t>(desk.ring_iova)) ||
        io_.write32(io_.cookie, DAGU_A650_CP_RB_BASE_HI, static_cast<uint32_t>(desk.ring_iova >> 32)) ||
        io_.write32(io_.cookie, DAGU_A650_CP_RB_RPTR_ADDR, static_cast<uint32_t>(desk.memptrs_iova)) ||
        io_.write32(io_.cookie, DAGU_A650_CP_RB_RPTR_ADDR_HI, static_cast<uint32_t>(desk.memptrs_iova >> 32)) ||
        io_.write32(io_.cookie, DAGU_A650_CP_RB_RPTR, 0U) ||
        io_.write32(io_.cookie, DAGU_A650_CP_RB_WPTR, 0U) ||
        io_.barrier(io_.cookie)) {
        stopped_ = true;
        __atomic_store_n(&failed_, true, __ATOMIC_RELEASE);
        return kIOReturnIOError;
    }

    __atomic_store_n(&current_, uint32_t(Desktop), __ATOMIC_RELEASE);
    next_ = Desktop;
    __atomic_store_n(&switching_, 0U, __ATOMIC_RELEASE);
    __atomic_store_n(&failed_, false, __ATOMIC_RELEASE);
    stopped_ = false;
    working_ = false;
    waiting_ = 0;
    until_ = 0;
    charged_ = GpuNow();
    return kIOReturnSuccess;
}

void
DaguTurnipRings::wipe()
{
    GpuHeld<GpuSpin> held(lock_);
    for (unsigned r = 0; r < Count; ++r) {
        if (rings_[r].record) {
            memset(rings_[r].record, 0, DAGU_A650_PREEMPT_RECORD_BYTES);
            if (io_.publish) (void)io_.publish(io_.cookie, rings_[r].record, DAGU_A650_PREEMPT_RECORD_BYTES);
        }
    }
}

void
DaguTurnipRings::stop()
{
    GpuHeld<GpuSpin> held(lock_);
    stopped_ = true;
    working_ = false;
}

uint32_t
DaguTurnipRings::completedRaw(unsigned ring) const
{
    if (ring >= Count || !rings_[ring].memptrs) return 0;
    if (io_.acquire) (void)io_.acquire(io_.cookie, rings_[ring].memptrs, 64U);
    return __atomic_load_n(&rings_[ring].memptrs[1], __ATOMIC_ACQUIRE);
}

uint32_t
DaguTurnipRings::completed(unsigned ring) const
{
    return completedRaw(ring);
}

uint32_t
DaguTurnipRings::lastSubmitted(unsigned ring) const
{
    GpuHeld<GpuSpin> held(lock_);
    return (ring < Count) ? rings_[ring].last_seq : 0U;
}

uint32_t
DaguTurnipRings::pendingCount(unsigned ring) const
{
    GpuHeld<GpuSpin> held(lock_);
    if (ring >= Count) return 0;
    const int32_t diff = static_cast<int32_t>(rings_[ring].last_seq - completedRaw(ring));
    return (diff > 0) ? static_cast<uint32_t>(diff) : 0U;
}

bool
DaguTurnipRings::busyLocked(unsigned ring) const
{
    return static_cast<int32_t>(rings_[ring].last_seq - completedRaw(ring)) > 0;
}

uint32_t
DaguTurnipRings::freeDwordsLocked(unsigned ring) const
{
    const RingState &st = rings_[ring];
    if (io_.acquire) (void)io_.acquire(io_.cookie, st.memptrs, 64U);
    const uint32_t rptr = __atomic_load_n(&st.memptrs[0], __ATOMIC_ACQUIRE) % st.ring_dwords;
    const uint32_t used = (st.wptr - rptr) & (st.ring_dwords - 1U);
    return (st.ring_dwords - 1U) - used;
}

void
DaguTurnipRings::emitWordLocked(RingState &r, uint32_t w)
{
    r.words[r.wptr] = w;
    r.wptr = (r.wptr + 1U) & (r.ring_dwords - 1U);
}

IOReturn
DaguTurnipRings::pushWptrLocked(unsigned ring)
{
    RingState &st = rings_[ring];
    if (st.published_wptr == st.wptr) return kIOReturnSuccess;
    if (io_.barrier(io_.cookie) ||
        io_.write32(io_.cookie, DAGU_A650_CP_RB_WPTR, st.wptr)) {
        return kIOReturnIOError;
    }
    st.published_wptr = st.wptr;
    return kIOReturnSuccess;
}

IOReturn
DaguTurnipRings::submit(unsigned ring, uint32_t context, const GpuIb *ibs, unsigned count, uint32_t *seq)
{
    if (ring >= Count || !seq || (count > 0 && !ibs) || count > GpuMaxIbs) {
        return kIOReturnBadArgument;
    }

    GpuHeld<GpuSpin> held(lock_);
    if (!attached_ || stopped_ || failed_) return kIOReturnNotReady;

    RingState &st = rings_[ring];
    const bool need_ctx_inv = (count > 0) && (st.reset_ctx || st.context != context);
    /* A6XX packet word budget:
     *   - context invalidate (6 dwords): 3x CP_EVENT_WRITE (CCU depth, CCU color, UCHE)
     *   - each IB: 4 dwords (CP_INDIRECT_BUFFER + lo + hi + dwords)
     *   - empty submit: 2 dwords (CP_NOP + 0)
     *   - fence: 5 dwords (CP_EVENT_WRITE CACHE_FLUSH_TS|IRQ + addr_lo + addr_hi + seq)
     *   - non-desktop yield marker: 2 dwords (CP_YIELD + 0) */
    const uint32_t needed = (need_ctx_inv ? 6U : 0U) +
                            (count ? count * 4U : 2U) +
                            5U +
                            ((ring != Desktop) ? 2U : 0U);
    if (freeDwordsLocked(ring) < needed) {
        return kIOReturnBusy;
    }

    const uint32_t next_seq = st.last_seq + 1U;

    if (need_ctx_inv) {
        emitWordLocked(st, pm4Type7(DAGU_A650_PM4_CP_EVENT_WRITE, 1U));
        emitWordLocked(st, DAGU_A650_EVENT_CCU_INVALIDATE_DEPTH);
        emitWordLocked(st, pm4Type7(DAGU_A650_PM4_CP_EVENT_WRITE, 1U));
        emitWordLocked(st, DAGU_A650_EVENT_CCU_INVALIDATE_COLOR);
        emitWordLocked(st, pm4Type7(DAGU_A650_PM4_CP_EVENT_WRITE, 1U));
        emitWordLocked(st, DAGU_A650_EVENT_CACHE_INVALIDATE);
        st.context = context;
        st.reset_ctx = false;
    }

    if (count == 0) {
        emitWordLocked(st, pm4Type7(DAGU_A650_PM4_CP_NOP, 1U));
        emitWordLocked(st, 0U);
    } else {
        for (unsigned i = 0; i < count; ++i) {
            emitWordLocked(st, pm4Type7(DAGU_A650_PM4_CP_INDIRECT_BUFFER, 3U));
            emitWordLocked(st, static_cast<uint32_t>(ibs[i].iova));
            emitWordLocked(st, static_cast<uint32_t>(ibs[i].iova >> 32));
            emitWordLocked(st, ibs[i].dwords & 0xfffffU);
        }
    }

    /* Emit A6XX CACHE_FLUSH_TS with IRQ writing next_seq to memptrs_iova + 4. */
    const uint64_t fence_iova = st.memptrs_iova + DAGU_A650_MEMPTRS_FENCE_OFFSET;
    emitWordLocked(st, pm4Type7(DAGU_A650_PM4_CP_EVENT_WRITE, 4U));
    emitWordLocked(st, DAGU_A650_EVENT_CACHE_FLUSH_TS | DAGU_A650_EVENT_IRQ_BIT);
    emitWordLocked(st, static_cast<uint32_t>(fence_iova));
    emitWordLocked(st, static_cast<uint32_t>(fence_iova >> 32));
    emitWordLocked(st, next_seq);

    if (ring != Desktop) {
        emitWordLocked(st, pm4Type7(DAGU_A650_PM4_CP_YIELD, 1U));
        emitWordLocked(st, 0U);
    }

    if (io_.publish) {
        (void)io_.publish(io_.cookie, st.words, static_cast<size_t>(st.ring_dwords) * 4U);
    }
    st.last_seq = next_seq;
    *seq = next_seq;

    /* Update preemption record wptr mirror for inactive rings; push CP_RB_WPTR if active. */
    st.record->wptr = st.wptr;
    if (io_.publish) (void)io_.publish(io_.cookie, st.record, sizeof(*st.record));

    if (ring == current_ && !switching_) {
        if (pushWptrLocked(ring) != kIOReturnSuccess) {
            stopped_ = true;
            __atomic_store_n(&failed_, true, __ATOMIC_RELEASE);
            return kIOReturnIOError;
        }
    }
    return kIOReturnSuccess;
}

void
DaguTurnipRings::enter(unsigned ring, uint64_t used)
{
    if (ring >= Count) return;
    GpuHeld<GpuSpin> held(lock_);
    if (ring == current_) working_ = false;
    const uint64_t floor = (least_ > GpuNsToAbs(AheadNs)) ? (least_ - GpuNsToAbs(AheadNs)) : 0ULL;
    __atomic_store_n(&used_[ring], (used > floor) ? used : floor, __ATOMIC_RELAXED);
}

void
DaguTurnipRings::chargeLocked(uint64_t now)
{
    if (working_ && now >= charged_) {
        __atomic_store_n(&used_[current_], used_[current_] + (now - charged_), __ATOMIC_RELAXED);
    }
    charged_ = now;
}

unsigned
DaguTurnipRings::pickNextRingLocked(uint64_t now, uint64_t *again)
{
    const uint64_t ahead = GpuNsToAbs(AheadNs);
    chargeLocked(now);

    const bool desktop_busy = busyLocked(Desktop);
    const bool cur_busy = busyLocked(current_);
    working_ = (current_ != Desktop) && cur_busy;

    unsigned best_app = current_;
    for (unsigned r = 1; r < Count; ++r) {
        if (r != current_ && busyLocked(r) &&
            (best_app == current_ || used_[r] < used_[best_app])) {
            best_app = r;
        }
    }

    if (best_app != current_ || working_) {
        const uint64_t least = (working_ && (best_app == current_ || used_[current_] < used_[best_app]))
                                   ? used_[current_]
                                   : used_[best_app];
        if (least > least_) least_ = least;
    }

    if (current_ == Desktop) {
        if (!cur_busy || best_app == current_) {
            waiting_ = 0;
            return best_app;
        }
        if (!waiting_) waiting_ = now;
        const uint64_t deadline = waiting_ + GpuNsToAbs(PatienceNs);
        if (now >= deadline) {
            waiting_ = 0;
            until_ = now + GpuNsToAbs(TurnNs);
            return best_app;
        }
        *again = deadline;
        return Desktop;
    }

    if (!cur_busy) {
        until_ = 0;
        return desktop_busy ? unsigned(Desktop) : best_app;
    }

    if (desktop_busy) {
        if (until_ && now < until_) {
            *again = until_;
            return current_;
        }
        until_ = 0;
        return Desktop;
    }

    until_ = 0;
    if (best_app != current_) {
        if (used_[current_] >= used_[best_app] + ahead) {
            return best_app;
        }
        *again = now + (used_[best_app] + ahead - used_[current_]);
    }
    return current_;
}

IOReturn
DaguTurnipRings::beginSwitchLocked(unsigned to)
{
    /* Level 0 for Desktop (switch at job boundary), level 1 for app rings (mid-IB preempt). */
    const uint32_t level = (current_ == Desktop) ? 0U : 1U;
    const uint32_t cntl = (level << 2) | 1U;
    const uint64_t rec_iova = rings_[to].record_iova;

    rings_[to].record->wptr = rings_[to].wptr;
    if (io_.publish) (void)io_.publish(io_.cookie, rings_[to].record, sizeof(*rings_[to].record));

    if (io_.write32(io_.cookie, DAGU_A650_CP_CONTEXT_SWITCH_SMMU_INFO_LO, static_cast<uint32_t>(smmu_info_iova_)) ||
        io_.write32(io_.cookie, DAGU_A650_CP_CONTEXT_SWITCH_SMMU_INFO_HI, static_cast<uint32_t>(smmu_info_iova_ >> 32)) ||
        io_.write32(io_.cookie, DAGU_A650_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_LO, static_cast<uint32_t>(rec_iova)) ||
        io_.write32(io_.cookie, DAGU_A650_CP_CONTEXT_SWITCH_PRIV_NON_SECURE_RESTORE_HI, static_cast<uint32_t>(rec_iova >> 32)) ||
        io_.write32(io_.cookie, DAGU_A650_CP_CONTEXT_SWITCH_NON_PRIV_RESTORE_LO, static_cast<uint32_t>(rec_iova)) ||
        io_.write32(io_.cookie, DAGU_A650_CP_CONTEXT_SWITCH_NON_PRIV_RESTORE_HI, static_cast<uint32_t>(rec_iova >> 32)) ||
        io_.barrier(io_.cookie) ||
        io_.write32(io_.cookie, DAGU_A650_CP_CONTEXT_SWITCH_CNTL, cntl)) {
        return kIOReturnIOError;
    }

    next_ = to;
    asked_ = GpuNow();
    __atomic_store_n(&switching_, 1U, __ATOMIC_RELEASE);
    working_ = false;
    return kIOReturnSuccess;
}

bool
DaguTurnipRings::finishSwitchLocked()
{
    uint32_t cntl = 0;
    if (io_.read32(io_.cookie, DAGU_A650_CP_CONTEXT_SWITCH_CNTL, &cntl)) {
        stopped_ = true;
        __atomic_store_n(&failed_, true, __ATOMIC_RELEASE);
        return false;
    }
    if (cntl & 1U) {
        return false; /* CP still completing context switch */
    }

    const uint64_t now = GpuNow();
    if (now >= asked_) {
        const uint32_t us = static_cast<uint32_t>(GpuAbsToNs(now - asked_) / 1000ULL);
        (void)times_.add(us);
    }
    __atomic_store_n(&current_, next_, __ATOMIC_RELEASE);
    __atomic_store_n(&switching_, 0U, __ATOMIC_RELEASE);
    charged_ = now;
    return true;
}

void
DaguTurnipRings::look()
{
    GpuHeld<GpuSpin> held(lock_);
    if (!attached_ || stopped_ || failed_) return;
    if (switching_ && !finishSwitchLocked()) return;

    IOReturn status = pushWptrLocked(current_);
    uint64_t again = 0;
    if (!status) {
        const uint64_t now = GpuNow();
        const unsigned to = pickNextRingLocked(now, &again);
        if (to != current_) {
            status = beginSwitchLocked(to);
        }
    }

    if (status) {
        stopped_ = true;
        __atomic_store_n(&failed_, true, __ATOMIC_RELEASE);
        return;
    }

    if (again && (!alarm_at_ || again < alarm_at_)) {
        alarm_at_ = again;
        GpuCallEnterDelayed(alarm_, again);
    }
}

bool
DaguTurnipRings::overdue(uint64_t now) const
{
    GpuHeld<GpuSpin> held(lock_);
    return switching_ && static_cast<int64_t>(now - asked_) >= static_cast<int64_t>(GpuNsToAbs(SwitchNs));
}

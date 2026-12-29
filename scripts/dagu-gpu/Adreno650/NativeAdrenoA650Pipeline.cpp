/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/*
 * Complete Adreno 650 (SM8250-AC, dagu) Kernel Metal Publishing Pipeline.
 *
 * Bridges NativeAdrenoGpuContextBuffers -> SQE microcode upload -> NativeAdrenoRing (A6xx) ->
 * NativeAdrenoCpInit (A6xx CP_ME_INIT) -> NativeAdrenoSubmit -> NativeAdrenoIrq (A6XX_INT_MASK) ->
 * native_adreno_publish (AGXDeviceUserClient for WindowServer & 7 concurrent Metal apps).
 *
 * Zero static C++ constructors: all objects are allocated dynamically inside
 * NativeAdrenoA650StartAndPublish() and retained for the lifetime of the GPU.
 */
#include <IOKit/IOLib.h>
#include <IOKit/IOMemoryDescriptor.h>
#include <kern/clock.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "NativeAdrenoABI.h"
#include "NativeAdrenoGpuContext.h"
#include "NativeAdrenoRing.h"
#include "NativeAdrenoCpInit.h"
#include "NativeAdrenoSubmit.h"
#include "NativeAdrenoIrq.h"
#include "NativeAdrenoTimer.h"

extern "C" IOReturn native_adreno_publish(
    NativeAdrenoVm *vm, NativeAdrenoSubmit *submit, NativeAdrenoRing *ring,
    const NativeAdrenoRingClock *clock, const NativeAdrenoTimer *timer,
    const NativeAdrenoAbiDeviceInfo *info, uint32_t input_bits, uint32_t output_bits);

namespace {

struct A650PlacementTag {};

} /* anonymous namespace */

inline void *operator new(size_t, A650PlacementTag, void *ptr) noexcept { return ptr; }
__attribute__((unused)) inline void operator delete(void *, A650PlacementTag, void *) noexcept {}

namespace {

struct A650MmioCookie {
    volatile uint8_t *kgsl;
    size_t            bytes;
};

struct A650IdleState {
    uint64_t last_idle_us;
    uint32_t spin_step;
};

struct A650LivePipeline {
    A650MmioCookie            mmio;
    A650IdleState             idle_state;
    NativeAdrenoRingIo        io;
    NativeAdrenoTimeIo        time_io;
    NativeAdrenoRingCache     cache;
    NativeAdrenoRingClock     clock;
    NativeAdrenoAbiDeviceInfo info;
    IOMemoryDescriptor       *descs[3];
    IOMemoryMap              *maps[3];
    void                     *virt[3];
    alignas(NativeAdrenoRing)   uint8_t ring_buf[sizeof(NativeAdrenoRing)];
    alignas(NativeAdrenoCpInit) uint8_t cp_buf[sizeof(NativeAdrenoCpInit)];
    alignas(NativeAdrenoSubmit) uint8_t submit_buf[sizeof(NativeAdrenoSubmit)];
    alignas(NativeAdrenoIrq)    uint8_t irq_buf[sizeof(NativeAdrenoIrq)];
    alignas(NativeAdrenoTimer)  uint8_t timer_buf[sizeof(NativeAdrenoTimer)];
    NativeAdrenoRing         *ring;
    NativeAdrenoCpInit       *cp;
    NativeAdrenoSubmit       *submit;
    NativeAdrenoIrq          *irq;
    NativeAdrenoTimer        *timer;
    bool                      published;
};

/* Zero-static-constructor, zero-operator-new static backing store for XNU -mkernel builds */
static A650LivePipeline g_a650_pipe_storage;
static A650LivePipeline *g_a650_pipe = nullptr;

static void
a650_cleanup_pipeline(A650LivePipeline *p)
{
    if (!p) return;
    if (p->timer)  { p->timer->~NativeAdrenoTimer();    p->timer = nullptr; }
    if (p->irq)    { p->irq->~NativeAdrenoIrq();        p->irq = nullptr; }
    if (p->submit) { p->submit->~NativeAdrenoSubmit();  p->submit = nullptr; }
    if (p->cp)     { p->cp->~NativeAdrenoCpInit();      p->cp = nullptr; }
    if (p->ring)   { p->ring->~NativeAdrenoRing();      p->ring = nullptr; }
    for (unsigned i = 0; i < 3U; i++) {
        if (p->maps[i])  { p->maps[i]->release();  p->maps[i] = nullptr; }
        if (p->descs[i]) { p->descs[i]->release(); p->descs[i] = nullptr; }
        p->virt[i] = nullptr;
    }
    p->published = false;
}

static int
a650_write32(void *cookie, uint32_t reg_dword, uint32_t val)
{
    auto *m = static_cast<A650MmioCookie *>(cookie);
    size_t off = static_cast<size_t>(reg_dword) * 4U;
    if (!m || !m->kgsl || off + 4U > m->bytes) return -1;
    *reinterpret_cast<volatile uint32_t *>(m->kgsl + off) = val;
#if defined(__aarch64__)
    /* Store-ordered barrier suffices for individual MMIO register writes; full dsb sy is issued by a650_barrier(). */
    __asm__ volatile("dsb st" ::: "memory");
#endif
    return 0;
}

static int
a650_read32(void *cookie, uint32_t reg_dword, uint32_t *out)
{
    auto *m = static_cast<A650MmioCookie *>(cookie);
    size_t off = static_cast<size_t>(reg_dword) * 4U;
    if (!m || !m->kgsl || !out || off + 4U > m->bytes) return -1;
    *out = *reinterpret_cast<volatile uint32_t *>(m->kgsl + off);
    return 0;
}

static int
a650_barrier(void *)
{
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __sync_synchronize();
#endif
    return 0;
}

/* Ring & memptrs are mapped non-cacheable (kIOMapInhibitCache), so DSB SY suffices */
static int
a650_cache_publish(void *, const volatile uint32_t *, size_t)
{
    return a650_barrier(nullptr);
}

static int
a650_cache_acquire(void *, volatile uint32_t *, size_t)
{
    return a650_barrier(nullptr);
}

static uint64_t
a650_now_us(void *)
{
    uint64_t abs_t = 0ULL, ns = 0ULL;
    clock_get_uptime(&abs_t);
    absolutetime_to_nanoseconds(abs_t, &ns);
    return ns / 1000ULL;
}

/* Adaptive exponential backoff fence wait:
 *   - First 4 polls:  2 us spin (low latency for fast UI / short compute fences vs fixed 25 us)
 *   - Next 4 polls:   8 us spin
 *   - Next 8 polls:   20 us spin
 *   - Sustained wait: IOSleep(1) so long GPU jobs yield the Cortex-A77 core instead of burning thermals */
static int
a650_idle(void *cookie)
{
    auto *st = static_cast<A650IdleState *>(cookie);
    if (!st) {
        IODelay(8U);
        return 0;
    }
    uint64_t now = a650_now_us(nullptr);
    uint64_t last = __atomic_load_n(&st->last_idle_us, __ATOMIC_RELAXED);
    uint32_t step = 0U;
    if (last == 0ULL || now < last || (now - last) > 2000ULL) {
        __atomic_store_n(&st->spin_step, 1U, __ATOMIC_RELAXED);
        step = 0U;
    } else {
        step = __atomic_fetch_add(&st->spin_step, 1U, __ATOMIC_RELAXED);
        if (step >= 32U) {
            __atomic_store_n(&st->spin_step, 32U, __ATOMIC_RELAXED);
        }
    }
    if (step < 4U) {
        IODelay(2U);
    } else if (step < 8U) {
        IODelay(8U);
    } else if (step < 16U) {
        IODelay(20U);
    } else {
        IOSleep(1U);
    }
    __atomic_store_n(&st->last_idle_us, a650_now_us(nullptr), __ATOMIC_RELAXED);
    return 0;
}

static void *
map_noncacheable(uint64_t phys, size_t bytes, IOMemoryDescriptor **out_desc, IOMemoryMap **out_map)
{
    IOMemoryDescriptor *d = IOMemoryDescriptor::withPhysicalAddress(
        static_cast<IOPhysicalAddress>(phys), static_cast<IOByteCount>(bytes), kIODirectionInOut);
    if (!d) return nullptr;
    IOMemoryMap *m = d->map(kIOMapInhibitCache);
    if (!m) {
        d->release();
        return nullptr;
    }
    *out_desc = d;
    *out_map = m;
    return reinterpret_cast<void *>(m->getVirtualAddress());
}

} /* anonymous namespace */

extern "C" IOReturn
NativeAdrenoA650StartAndPublish(
    volatile uint8_t *kgsl_virt, size_t kgsl_bytes,
    const uint8_t *sqe_fw, size_t sqe_bytes,
    uint32_t *cp_fence_out, uint32_t *irq_mask_out)
{
    if (g_a650_pipe && g_a650_pipe->published) return kIOReturnSuccess;
    if (!kgsl_virt || kgsl_bytes < 0x30000U || !sqe_fw || sqe_bytes <= 4U) return kIOReturnBadArgument;

    NativeAdrenoVm *vm = NativeAdrenoGpuContextVm();
    if (!vm) return kIOReturnNotReady;

    NativeAdrenoGpuBuffer bufs[GpuBufferCount];
    IOReturn st = NativeAdrenoGpuContextBuffers(bufs);
    if (st != kIOReturnSuccess) return st;
    if (sqe_bytes - 4U > bufs[0].bytes) return kIOReturnNoSpace;

    A650LivePipeline *p = &g_a650_pipe_storage;
    memset(p, 0, sizeof(*p));

    /* Map [0]=sqe, [1]=ring, [2]=memptrs non-cacheable */
    for (unsigned i = 0; i < 3U; i++) {
        p->virt[i] = map_noncacheable(bufs[i].physical, bufs[i].bytes, &p->descs[i], &p->maps[i]);
        if (!p->virt[i]) {
            a650_cleanup_pipeline(p);
            return kIOReturnNoMemory;
        }
    }

    /* Copy SQE microcode without its 4-byte header dword (per Linux adreno_fw_create_bo) */
    memset(p->virt[0], 0, bufs[0].bytes);
    memcpy(p->virt[0], sqe_fw + 4U, sqe_bytes - 4U);
    memset(p->virt[1], 0, bufs[1].bytes);
    memset(p->virt[2], 0, bufs[2].bytes);
    a650_barrier(nullptr);

    p->mmio = { kgsl_virt, kgsl_bytes };
    p->idle_state = { 0ULL, 0U };
    p->io = { &p->mmio, a650_write32, a650_read32, a650_barrier, nullptr, nullptr };
    p->time_io = { &p->mmio, a650_read32 };
    p->cache = { nullptr, a650_cache_publish, a650_cache_acquire };
    p->clock = { &p->idle_state, a650_now_us, a650_idle };

    p->ring   = new (A650PlacementTag{}, p->ring_buf)   NativeAdrenoRing();
    p->cp     = new (A650PlacementTag{}, p->cp_buf)     NativeAdrenoCpInit();
    p->submit = new (A650PlacementTag{}, p->submit_buf) NativeAdrenoSubmit();
    p->irq    = new (A650PlacementTag{}, p->irq_buf)    NativeAdrenoIrq();
    p->timer  = new (A650PlacementTag{}, p->timer_buf)  NativeAdrenoTimer();

    /* 0. Core Adreno 650 KGSL hw_init register sequence (Linux a6xx_hw_init for A650):
     *    program UCHE trap/write-thru base (0x1FC00000 matching DeviceInfo), CP ROQ thresholds,
     *    CP_MEM_POOL_SIZE, RBBM mode/secvid, and GBIF QSB sidebands BEFORE releasing SQE. */
    static const struct { uint32_t reg; uint32_t val; } kA650HwInit[] = {
        { 0x0018U, 0x00000044U }, /* RBBM_MODE_CNTL (A650 default) */
        { 0x3c03U, 0x00001620U }, /* GBIF_QSB_SIDE0 */
        { 0x3c04U, 0x00100000U }, /* GBIF_QSB_SIDE1 */
        { 0x3c05U, 0x00001c04U }, /* GBIF_QSB_SIDE2 */
        { 0x3c06U, 0x00000000U }, /* GBIF_QSB_SIDE3 */
        { 0x0e09U, 0x1FC00000U }, /* UCHE_TRAP_BASE_LO */
        { 0x0e0aU, 0x00000000U }, /* UCHE_TRAP_BASE_HI */
        { 0x0e0bU, 0x1FC00000U }, /* UCHE_WRITE_THRU_BASE_LO */
        { 0x0e0cU, 0x00000000U }, /* UCHE_WRITE_THRU_BASE_HI */
        { 0x08c1U, 0x01040100U }, /* CP_ROQ_THRESHOLDS_1 (A650) */
        { 0x08c2U, 0x01000080U }, /* CP_ROQ_THRESHOLDS_2 (A650) */
        { 0x08c3U, 0x00000020U }, /* CP_MEM_POOL_SIZE */
        { 0xf803U, 0x00000000U }, /* RBBM_SECVID_TSB_CNTL */
    };
    for (unsigned i = 0U; i < sizeof(kA650HwInit) / sizeof(kA650HwInit[0]); ++i) {
        if (a650_write32(&p->mmio, kA650HwInit[i].reg, kA650HwInit[i].val)) {
            a650_cleanup_pipeline(p);
            return kIOReturnIOError;
        }
    }
    a650_barrier(nullptr);

    /* 1. Attach A6xx ring (generation=6) & CP always-on timer BEFORE releasing SQE */
    st = p->timer->attach(&p->time_io, NativeAdrenoTimeCp);
    if (st != kIOReturnSuccess) { a650_cleanup_pipeline(p); return st; }
    st = p->ring->setGeneration(6U);
    if (st != kIOReturnSuccess) { a650_cleanup_pipeline(p); return st; }
    st = p->ring->attach(&p->io, &p->cache, p->virt[1], bufs[1].bytes, bufs[1].iova,
                         p->virt[2], bufs[2].bytes, bufs[2].iova);
    if (st != kIOReturnSuccess) { a650_cleanup_pipeline(p); return st; }

    /* 2. Program A6XX_INT_MASK on RBBM_INT_0_MASK (SPI 300) */
    uint32_t programmed_mask = 0U;
    st = p->irq->attach(&p->io);
    if (st != kIOReturnSuccess) { a650_cleanup_pipeline(p); return st; }
    st = p->irq->setGeneration(6U);
    if (st != kIOReturnSuccess) { a650_cleanup_pipeline(p); return st; }
    st = p->irq->programMask(&programmed_mask);
    if (st != kIOReturnSuccess) { a650_cleanup_pipeline(p); return st; }

    /* 3. Program CP_SQE_INSTR_BASE_LO/HI (0x0830/0x0831) & release CP_SQE_CNTL (0x0838) now that ring is armed */
    if (a650_write32(&p->mmio, 0x0830U, static_cast<uint32_t>(bufs[0].iova)) ||
        a650_write32(&p->mmio, 0x0831U, static_cast<uint32_t>(bufs[0].iova >> 32)) ||
        a650_write32(&p->mmio, 0x0838U, 1U)) {
        a650_cleanup_pipeline(p);
        return kIOReturnIOError;
    }

    /* 4. Submit A6xx CP_ME_INIT and wait for fence */
    NativeAdrenoCpInitConfig cp_cfg{};
    cp_cfg.sqe_iova = bufs[0].iova;
    cp_cfg.pwrup_reglist_iova = 0ULL;
    cp_cfg.sqe_base_programmed = 1U;
    cp_cfg.generation = 6U;
    uint32_t cp_fence = 0U;
    st = p->cp->run(&p->io, p->ring, &cp_cfg, &cp_fence);
    if (st != kIOReturnSuccess) { a650_cleanup_pipeline(p); return st; }

    uint32_t observed = 0U;
    if (p->ring->wait(cp_fence, &p->clock, 200000U, &observed) != NativeAdrenoRingFenceComplete) {
        a650_cleanup_pipeline(p);
        return kIOReturnTimeout;
    }

    /* 5. Attach NativeAdrenoSubmit to VM & Ring */
    st = p->submit->attach(vm, p->ring);
    if (st != kIOReturnSuccess) { a650_cleanup_pipeline(p); return st; }

    /* 6. Publish exact dagu Adreno 650 (UBWC 4.0, HBB=16, 3 MiB GMEM, 8-ch macrotile) to AGXDeviceUserClient */
    p->info.chip_id          = 0x06050002U;
    p->info.gmem_bytes       = 3U * 1024U * 1024U;
    p->info.gmem_base        = 0ULL;
    p->info.uche_trap_base   = 0x1FC00000ULL;
    p->info.va_start         = 0x20000000ULL;
    p->info.va_size          = 0x60000000ULL;
    p->info.highest_bank_bit = 16U;
    p->info.ubwc_swizzle     = 6U;
    p->info.macrotile_mode   = 1U;
    p->info.ubwc_version     = 4U;
    p->info.flags            = NativeAdrenoDeviceClientIova;
    p->info.reserved         = 0U;

    st = native_adreno_publish(vm, p->submit, p->ring, &p->clock, p->timer, &p->info, 32U, 40U);
    if (st != kIOReturnSuccess) { a650_cleanup_pipeline(p); return st; }

    p->published = true;
    g_a650_pipe = p;
    if (cp_fence_out) *cp_fence_out = cp_fence;
    if (irq_mask_out) *irq_mask_out = programmed_mask;
    return kIOReturnSuccess;
}

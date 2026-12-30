/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Adreno 650 (SM8250-AC, dagu) TurnipMetal kernel bridge:
 *   - GpuSpace (39-bit GPU VA, 36-bit PA, ArmSmmu4KPaged dynamic 4 KiB tables)
 *   - GpuWalker (SM8250 GPU SMMU-500 0x03DA0000 CB0 ASID 1 TLBIVAL/TLBIASID/TLBSYNC)
 *   - DaguTurnipRings (4-ring preemptive A650 CP: RB0 Desktop + RB1..3 fair apps)
 *   - GpuPower (bridged to DaguGpuProbe GMU GX power/DVFS callbacks)
 *   - DaguTurnipGpuService publishing MetalPluginName="TurnipMetal" / MetalPluginClassName="TurnipMetalDevice"
 *
 * Zero static C++ constructors: all state lives in zero-initialized storage constructed
 * on demand inside DaguTurnipA650StartAndPublish(). */
#include "DaguTurnipDevice.h"
#include "DaguTurnipRings.h"
#include "ArmSmmu4KProgram.h"
#include "ArmSmmu4KStreams.h"

#include <IOKit/IOLib.h>
#include <IOKit/IOPlatformExpert.h>
#include <IOKit/IOService.h>
#include <IOKit/IOUserClient.h>
#include <kern/clock.h>
#include <string.h>

#include "GpuDevice.h"
#include "GpuUserClient.h"

namespace {

struct DaguTurnipPlacement {};

} /* anonymous namespace */

inline void *operator new(size_t, DaguTurnipPlacement, void *ptr) noexcept { return ptr; }
__attribute__((unused)) inline void operator delete(void *, DaguTurnipPlacement, void *) noexcept {}

/* IOKit service published for Metal / OpenGL discovery when dagu-gpu-driver=turnip. */
class DaguTurnipGpuService final : public IOService {
    OSDeclareFinalStructors(DaguTurnipGpuService)
public:
    IOReturn newUserClient(task_t owningTask, void *securityID, UInt32 type,
                           OSDictionary *properties, IOUserClient **handler) APPLE_KEXT_OVERRIDE
    {
        return GpuNewUserClient(this, owningTask, securityID, type, properties, handler);
    }
};
OSDefineMetaClassAndFinalStructors(DaguTurnipGpuService, IOService)

namespace {

enum : uint32_t {
    kA650SmmuBank         = 0U,
    kA650SmmuAsid         = 1U,
    kA650TlbPollBudget    = 10000U,
    kA650RingBytes        = 32U * 1024U,
    kA650MemptrsBytes     = 4096U,
    kA650RecordBytes      = 4096U,
    kA650SmmuInfoBytes    = 4096U,
    kA650SqeAlignBytes    = 64U * 1024U,
    kA650InputBits        = 39U,
    kA650OutputBits       = 36U,          /* SM8250 GPU SMMU-500 36-bit PA */
};

enum : uint64_t {
    kA650ReservedBaseIova = 0x01000000ULL,
    kA650PoolStartIova    = 0x20000000ULL,
    kA650SpaceBytes       = (1ULL << 39), /* 512 GiB GPU VA aperture */
};

struct A650SmmuWalkerCtx {
    volatile uint8_t      *smmu;
    size_t                 smmu_bytes;
    uint64_t               context_offset;
    ArmSmmu4KIo            io;
    ArmSmmu4KConfig        lower_cfg;
    ArmSmmu4KResult        lower_res;
    ArmSmmu4KContextConfig ctx_cfg;
    ArmSmmu4KStreamState   stream_state;
    bool                   asleep;
    bool                   faulted;
};

struct A650MmioCtx {
    volatile uint8_t *kgsl;
    size_t            kgsl_bytes;
};

struct DaguTurnipRuntime {
    A650MmioCtx          mmio;
    A650SmmuWalkerCtx    walker;
    DaguTurnipPowerHooks power_hooks;
    bool                 has_power_hooks;
    volatile uint32_t    power_holders;

    /* Kernel-owned GPU allocations inside GpuSpace (reserved below pool_start):
     *   sqe_mem, ring_mem[4], memptrs_mem[4], record_mem[4], smmu_info_mem */
    GpuMemory            sqe_mem;
    GpuRange             sqe_range;
    GpuMemory            ring_mem[GpuRings::Count];
    GpuRange             ring_range[GpuRings::Count];
    GpuMemory            memptrs_mem[GpuRings::Count];
    GpuRange             memptrs_range[GpuRings::Count];
    GpuMemory            record_mem[GpuRings::Count];
    GpuRange             record_range[GpuRings::Count];
    GpuMemory            smmu_info_mem;
    GpuRange             smmu_info_range;

    alignas(GpuSpace)        uint8_t space_buf[sizeof(GpuSpace)];
    alignas(DaguTurnipRings) uint8_t rings_buf[sizeof(DaguTurnipRings)];
    alignas(GpuDevice)       uint8_t device_buf[sizeof(GpuDevice)];

    GpuSpace            *space;
    DaguTurnipRings     *rings;
    GpuDevice           *device;
    DaguTurnipGpuService *service;
    bool                 started;
};

static DaguTurnipRuntime g_turnip_storage;
static DaguTurnipRuntime *g_turnip = nullptr;

static int
kgsl_write32(void *cookie, uint32_t reg_dword, uint32_t val)
{
    auto *m = static_cast<A650MmioCtx *>(cookie);
    const size_t off = static_cast<size_t>(reg_dword) * 4U;
    if (!m || !m->kgsl || off + 4U > m->kgsl_bytes) return -1;
    *reinterpret_cast<volatile uint32_t *>(m->kgsl + off) = val;
#if defined(__aarch64__)
    __asm__ volatile("dsb st" ::: "memory");
#endif
    return 0;
}

static int
kgsl_read32(void *cookie, uint32_t reg_dword, uint32_t *out)
{
    auto *m = static_cast<A650MmioCtx *>(cookie);
    const size_t off = static_cast<size_t>(reg_dword) * 4U;
    if (!m || !m->kgsl || !out || off + 4U > m->kgsl_bytes) return -1;
    *out = *reinterpret_cast<volatile uint32_t *>(m->kgsl + off);
    return 0;
}

static int
kgsl_barrier(void *)
{
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __sync_synchronize();
#endif
    return 0;
}

static int
kgsl_publish(void *, const volatile void *addr, size_t bytes)
{
    if (!addr || !bytes) return 0;
    const uintptr_t base = reinterpret_cast<uintptr_t>(addr) & ~uintptr_t(GpuPageSize - 1U);
    const uintptr_t end = (reinterpret_cast<uintptr_t>(addr) + bytes + GpuPageSize - 1U) & ~uintptr_t(GpuPageSize - 1U);
    return (GpuCacheMaintain(reinterpret_cast<void *>(base), end - base, GpuCacheClean) == kIOReturnSuccess) ? 0 : -1;
}

static int
kgsl_acquire(void *, volatile void *addr, size_t bytes)
{
    if (!addr || !bytes) return 0;
    const uintptr_t base = reinterpret_cast<uintptr_t>(addr) & ~uintptr_t(GpuPageSize - 1U);
    const uintptr_t end = (reinterpret_cast<uintptr_t>(addr) + bytes + GpuPageSize - 1U) & ~uintptr_t(GpuPageSize - 1U);
    return (GpuCacheMaintain(reinterpret_cast<void *>(base), end - base, GpuCacheInvalidate) == kIOReturnSuccess) ? 0 : -1;
}

static int
smmu_read32(void *cookie, size_t off, uint32_t *out)
{
    auto *w = static_cast<A650SmmuWalkerCtx *>(cookie);
    if (!w || !w->smmu || !out || off + 4U > w->smmu_bytes) return -1;
    *out = *reinterpret_cast<volatile uint32_t *>(w->smmu + off);
    return 0;
}

static int
smmu_write32(void *cookie, size_t off, uint32_t val)
{
    auto *w = static_cast<A650SmmuWalkerCtx *>(cookie);
    if (!w || !w->smmu || off + 4U > w->smmu_bytes) return -1;
    *reinterpret_cast<volatile uint32_t *>(w->smmu + off) = val;
    return 0;
}

static int
smmu_write64(void *cookie, size_t off, uint64_t val)
{
    auto *w = static_cast<A650SmmuWalkerCtx *>(cookie);
    if (!w || !w->smmu || off + 8U > w->smmu_bytes) return -1;
    *reinterpret_cast<volatile uint32_t *>(w->smmu + off) = static_cast<uint32_t>(val);
    *reinterpret_cast<volatile uint32_t *>(w->smmu + off + 4U) = static_cast<uint32_t>(val >> 32);
    return 0;
}

static int
smmu_read64(void *cookie, size_t off, uint64_t *out)
{
    auto *w = static_cast<A650SmmuWalkerCtx *>(cookie);
    if (!w || !w->smmu || !out || off + 8U > w->smmu_bytes) return -1;
    const uint64_t lo = *reinterpret_cast<volatile uint32_t *>(w->smmu + off);
    const uint64_t hi = *reinterpret_cast<volatile uint32_t *>(w->smmu + off + 4U);
    *out = lo | (hi << 32);
    return 0;
}

static int
smmu_barrier(void *)
{
#if defined(__aarch64__)
    __asm__ volatile("dsb sy" ::: "memory");
#else
    __sync_synchronize();
#endif
    return 0;
}

/* GpuWalker callbacks backed by SM8250 GPU SMMU-500 (ArmSmmu4KProgram). */
static IOReturn
walker_flush(void *ctx, uint64_t iova, uint64_t bytes)
{
    auto *w = static_cast<A650SmmuWalkerCtx *>(ctx);
    if (!w || !w->smmu || w->asleep || w->faulted) return kIOReturnNotReady;

    ArmSmmu4KProgramResult res{};
    const uint64_t pages = bytes / GpuPageSize;
    ArmSmmu4KStatus st = ArmSmmu4KArgument;
    if (pages > 0 && pages <= ArmSmmu4KTlbPageLimit) {
        const ArmSmmu4KRange rng = { iova, 0ULL, bytes, ArmSmmu4KRead, 0U, 3U };
        st = ArmSmmu4KSyncContextTlbPages(&w->io, w->context_offset, kA650SmmuAsid,
                                         &rng, 1U, kA650TlbPollBudget, &res);
    } else {
        st = ArmSmmu4KSyncContextTlb(&w->io, w->context_offset, kA650SmmuAsid,
                                     /*all=*/0U, kA650TlbPollBudget, &res);
    }
    return (st == ArmSmmu4KSuccess) ? kIOReturnSuccess : kIOReturnNotReady;
}

static bool
walker_still(void *ctx)
{
    auto *w = static_cast<A650SmmuWalkerCtx *>(ctx);
    return !w || w->asleep || w->faulted;
}

static IOReturn
walker_settle(void *ctx)
{
    auto *w = static_cast<A650SmmuWalkerCtx *>(ctx);
    if (!w || !w->smmu || w->faulted) return kIOReturnNotReady;
    ArmSmmu4KProgramResult res{};
    const ArmSmmu4KStatus st = ArmSmmu4KSyncContextTlb(&w->io, w->context_offset, kA650SmmuAsid,
                                                       /*all=*/0U, kA650TlbPollBudget, &res);
    return (st == ArmSmmu4KSuccess) ? kIOReturnSuccess : kIOReturnIOError;
}

static void
walker_fault(void *ctx)
{
    auto *w = static_cast<A650SmmuWalkerCtx *>(ctx);
    if (!w) return;
    w->faulted = true;
    /* Clear SCTLR.M on CB0 so subsequent GPU accesses fault cleanly until full reset. */
    if (w->smmu && w->context_offset + 4ULL <= w->smmu_bytes) {
        (void)smmu_write32(w, static_cast<size_t>(w->context_offset), 0U);
        (void)smmu_barrier(w);
    }
}

static IOReturn
walker_discard(void *, uint64_t)
{
    /* SM8250 SMMU-500 has no per-page silent write-discard; GpuSpace falls back to read-only zero page. */
    return kIOReturnUnsupported;
}

/* GpuPower callbacks (delegate to DaguGpuProbe hooks when registered, else always-awake defaults). */
static IOReturn
power_acquire(void *ctx)
{
    auto *rt = static_cast<DaguTurnipRuntime *>(ctx);
    if (rt->has_power_hooks && rt->power_hooks.acquire) {
        const IOReturn st = rt->power_hooks.acquire(rt->power_hooks.cookie);
        if (st != kIOReturnSuccess) return st;
    }
    __atomic_fetch_add(&rt->power_holders, 1U, __ATOMIC_ACQ_REL);
    rt->walker.asleep = false;
    return kIOReturnSuccess;
}

static void
power_release(void *ctx)
{
    auto *rt = static_cast<DaguTurnipRuntime *>(ctx);
    __atomic_fetch_sub(&rt->power_holders, 1U, __ATOMIC_ACQ_REL);
    if (rt->has_power_hooks && rt->power_hooks.release) {
        rt->power_hooks.release(rt->power_hooks.cookie);
    }
}

static bool
power_awake(void *ctx)
{
    auto *rt = static_cast<DaguTurnipRuntime *>(ctx);
    if (rt->has_power_hooks && rt->power_hooks.awake) {
        return rt->power_hooks.awake(rt->power_hooks.cookie);
    }
    return !rt->walker.asleep;
}

static void
power_placed(void *ctx)
{
    auto *rt = static_cast<DaguTurnipRuntime *>(ctx);
    if (rt->has_power_hooks && rt->power_hooks.placed) {
        rt->power_hooks.placed(rt->power_hooks.cookie);
    }
}

static bool
power_polled(void *ctx)
{
    auto *rt = static_cast<DaguTurnipRuntime *>(ctx);
    if (rt->has_power_hooks && rt->power_hooks.polled) {
        return rt->power_hooks.polled(rt->power_hooks.cookie);
    }
    /* Safe default: poll until GICv3 SPI 300 IRQ routing is confirmed on real silicon. */
    return true;
}

static void
power_ring_failed(void *ctx)
{
    auto *rt = static_cast<DaguTurnipRuntime *>(ctx);
    if (rt->has_power_hooks && rt->power_hooks.ring_failed) {
        rt->power_hooks.ring_failed(rt->power_hooks.cookie);
    }
}

static void
power_log(const char *line)
{
    if (g_turnip && g_turnip->has_power_hooks && g_turnip->power_hooks.log) {
        g_turnip->power_hooks.log(line);
        return;
    }
    if (line) IOLog("DaguTurnipA650: %s\n", line);
}

static IOReturn
allocAndMapKernelBuffer(GpuSpace *space, GpuMemory &mem, GpuRange &range,
                        uint64_t iova, size_t bytes, unsigned perms, bool contiguous)
{
    IOReturn st = mem.allocate(bytes, kA650OutputBits, contiguous);
    if (st != kIOReturnSuccess) return st;
    st = space->reserveAt(&range, iova, bytes);
    if (st != kIOReturnSuccess) {
        mem.release();
        return st;
    }
    st = space->map(&range, mem, {perms, false});
    if (st != kIOReturnSuccess) {
        space->release(&range);
        mem.release();
        return st;
    }
    return kIOReturnSuccess;
}

static uint64_t
readA650AlwaysOnCounter(A650MmioCtx *mmio)
{
    /* Adreno 650 RBBM_ALWAYSON_COUNTER_LO/HI (0x0400 / 0x0401). */
    uint32_t hi1 = 0, lo = 0, hi2 = 0;
    for (unsigned tries = 0; tries < 8U; ++tries) {
        if (kgsl_read32(mmio, 0x0401U, &hi1) ||
            kgsl_read32(mmio, 0x0400U, &lo) ||
            kgsl_read32(mmio, 0x0401U, &hi2)) {
            return 0ULL;
        }
        if (hi1 == hi2) return (static_cast<uint64_t>(hi1) << 32) | lo;
    }
    return (static_cast<uint64_t>(hi2) << 32) | lo;
}

static void
cleanupRuntime(DaguTurnipRuntime *rt)
{
    if (!rt) return;
    if (rt->rings)  { rt->rings->stop(); rt->rings->~DaguTurnipRings(); rt->rings = nullptr; }
    if (rt->device) { rt->device->~GpuDevice(); rt->device = nullptr; }
    if (rt->space) {
        auto drop = [&](GpuRange &r, GpuMemory &m) {
            if (r.mapped) rt->space->unmap(&r);
            if (r.bytes)  rt->space->release(&r);
            m.release();
        };
        drop(rt->smmu_info_range, rt->smmu_info_mem);
        for (unsigned i = 0; i < GpuRings::Count; ++i) {
            drop(rt->record_range[i], rt->record_mem[i]);
            drop(rt->memptrs_range[i], rt->memptrs_mem[i]);
            drop(rt->ring_range[i], rt->ring_mem[i]);
        }
        drop(rt->sqe_range, rt->sqe_mem);
        rt->space->~GpuSpace();
        rt->space = nullptr;
    }
    if (rt->service) {
        rt->service->release();
        rt->service = nullptr;
    }
    rt->started = false;
}

} /* anonymous namespace */

extern "C" IOReturn
DaguTurnipA650StartAndPublish(
    volatile uint8_t *kgsl_virt, size_t kgsl_bytes,
    volatile uint8_t *smmu_virt, size_t smmu_bytes,
    const uint8_t *sqe_fw, size_t sqe_bytes,
    const struct DaguTurnipPowerHooks *power_hooks)
{
    if (g_turnip && g_turnip->started) return kIOReturnSuccess;
    if (!kgsl_virt || kgsl_bytes < 0x30000U || !smmu_virt || smmu_bytes < 0x20000U ||
        !sqe_fw || sqe_bytes <= 4U) {
        return kIOReturnBadArgument;
    }

    DaguTurnipRuntime *rt = &g_turnip_storage;
    memset(rt, 0, sizeof(*rt));
    rt->mmio = { kgsl_virt, kgsl_bytes };
    if (power_hooks) {
        rt->power_hooks = *power_hooks;
        rt->has_power_hooks = true;
    }

    rt->space  = new (DaguTurnipPlacement{}, rt->space_buf)  GpuSpace();
    rt->rings  = new (DaguTurnipPlacement{}, rt->rings_buf)  DaguTurnipRings();
    rt->device = new (DaguTurnipPlacement{}, rt->device_buf) GpuDevice();

    /* 1. Prepare 39-bit paged GPU VA space (ArmSmmu4KPaged). */
    uint64_t root_ttbr0 = 0;
    IOReturn st = rt->space->prepare({kA650InputBits, kA650OutputBits, kA650SpaceBytes,
                                      kA650PoolStartIova, kA650SpaceBytes}, &root_ttbr0);
    if (st != kIOReturnSuccess) {
        cleanupRuntime(rt);
        return st;
    }

    /* 2. Program SM8250 GPU SMMU-500 CB0 (ASID 1) and attach the 4 Adreno 650 GPU streams. */
    rt->walker.smmu = smmu_virt;
    rt->walker.smmu_bytes = smmu_bytes;
    rt->walker.io = { &rt->walker, smmu_bytes, smmu_read32, smmu_read64, smmu_write32, smmu_write64, smmu_barrier };
    rt->walker.lower_cfg = { kA650InputBits, kA650OutputBits, root_ttbr0, 1U };
    rt->walker.lower_res = { root_ttbr0, 0xff44ULL, 1U, 0U, 1U, 0U };
    rt->walker.ctx_cfg = {
        &rt->walker.lower_cfg, nullptr,
        &rt->walker.lower_res, nullptr,
        0U, 0U, kA650SmmuAsid, 1U, 0U, 1U
    };

    ArmSmmu4KProgramResult prog_res{};
    if (ArmSmmu4KProgramDisabledContext(&rt->walker.io, kA650SmmuBank, &rt->walker.ctx_cfg,
                                        kA650TlbPollBudget, &prog_res) != ArmSmmu4KSuccess) {
        cleanupRuntime(rt);
        return kIOReturnIOError;
    }
    rt->walker.context_offset = prog_res.context_offset;

    static const ArmSmmu4KStream kA650GpuStreams[4] = {
        { 2U, 0x0000U }, { 3U, 0x0001U }, { 4U, 0x0002U }, { 5U, 0x0003U }
    };
    ArmSmmu4KStreamResult stream_res{};
    if (ArmSmmu4KAttachStreams(&rt->walker.io, &rt->walker.stream_state, kA650GpuStreams, 4U,
                               kA650SmmuBank, &rt->walker.ctx_cfg, &stream_res) != ArmSmmu4KSuccess) {
        cleanupRuntime(rt);
        return kIOReturnIOError;
    }

    st = rt->space->attach({&rt->walker, root_ttbr0, walker_flush, walker_still,
                            walker_settle, walker_fault, walker_discard});
    if (st != kIOReturnSuccess) {
        cleanupRuntime(rt);
        return st;
    }

    /* 3. Allocate & map SQE microcode + 4 rings + 4 memptrs + 4 preempt records + SMMU info. */
    uint64_t next_iova = kA650ReservedBaseIova;
    const size_t sqe_payload = sqe_bytes - 4U;
    const size_t sqe_alloc = (sqe_payload + kA650SqeAlignBytes - 1U) & ~size_t(kA650SqeAlignBytes - 1U);
    st = allocAndMapKernelBuffer(rt->space, rt->sqe_mem, rt->sqe_range, next_iova, sqe_alloc,
                                 ArmSmmu4KRead | ArmSmmu4KExecute | ArmSmmu4KPrivileged, true);
    if (st != kIOReturnSuccess) { cleanupRuntime(rt); return st; }
    memcpy(rt->sqe_mem.mapping(), sqe_fw + 4U, sqe_payload);
    (void)GpuCacheMaintain(rt->sqe_mem.mapping(), sqe_alloc, GpuCacheClean);
    next_iova += sqe_alloc + GpuPageSize;

    DaguA650RingBuffer ring_bufs[GpuRings::Count]{};
    DaguA650RingBuffer memptrs_bufs[GpuRings::Count]{};
    DaguA650RingBuffer record_bufs[GpuRings::Count]{};

    for (unsigned r = 0; r < GpuRings::Count; ++r) {
        next_iova = (next_iova + kA650RingBytes - 1U) & ~uint64_t(kA650RingBytes - 1U);
        st = allocAndMapKernelBuffer(rt->space, rt->ring_mem[r], rt->ring_range[r], next_iova,
                                     kA650RingBytes, ArmSmmu4KRead | ArmSmmu4KPrivileged, true);
        if (st != kIOReturnSuccess) { cleanupRuntime(rt); return st; }
        ring_bufs[r] = { rt->ring_mem[r].mapping(), next_iova, kA650RingBytes };
        next_iova += kA650RingBytes;

        st = allocAndMapKernelBuffer(rt->space, rt->memptrs_mem[r], rt->memptrs_range[r], next_iova,
                                     kA650MemptrsBytes, ArmSmmu4KRead | ArmSmmu4KWrite | ArmSmmu4KPrivileged, true);
        if (st != kIOReturnSuccess) { cleanupRuntime(rt); return st; }
        memptrs_bufs[r] = { rt->memptrs_mem[r].mapping(), next_iova, kA650MemptrsBytes };
        next_iova += kA650MemptrsBytes;

        st = allocAndMapKernelBuffer(rt->space, rt->record_mem[r], rt->record_range[r], next_iova,
                                     kA650RecordBytes, ArmSmmu4KRead | ArmSmmu4KWrite | ArmSmmu4KPrivileged, true);
        if (st != kIOReturnSuccess) { cleanupRuntime(rt); return st; }
        record_bufs[r] = { rt->record_mem[r].mapping(), next_iova, kA650RecordBytes };
        next_iova += kA650RecordBytes;
    }

    st = allocAndMapKernelBuffer(rt->space, rt->smmu_info_mem, rt->smmu_info_range, next_iova,
                                 kA650SmmuInfoBytes, ArmSmmu4KRead | ArmSmmu4KWrite | ArmSmmu4KPrivileged, true);
    if (st != kIOReturnSuccess) { cleanupRuntime(rt); return st; }
    const DaguA650RingBuffer smmu_info_buf = { rt->smmu_info_mem.mapping(), next_iova, kA650SmmuInfoBytes };

    /* 4. Program Adreno 650 KGSL hw_init registers (matching Linux a6xx_hw_init for A650). */
    static const struct { uint32_t reg; uint32_t val; } kA650HwInit[] = {
        { 0x0018U, 0x00000044U }, /* RBBM_MODE_CNTL */
        { 0x3c03U, 0x00001620U }, /* GBIF_QSB_SIDE0 */
        { 0x3c04U, 0x00100000U }, /* GBIF_QSB_SIDE1 */
        { 0x3c05U, 0x00001c04U }, /* GBIF_QSB_SIDE2 */
        { 0x3c06U, 0x00000000U }, /* GBIF_QSB_SIDE3 */
        { 0x0e09U, 0x1FC00000U }, /* UCHE_TRAP_BASE_LO */
        { 0x0e0aU, 0x00000000U }, /* UCHE_TRAP_BASE_HI */
        { 0x0e0bU, 0x1FC00000U }, /* UCHE_WRITE_THRU_BASE_LO */
        { 0x0e0cU, 0x00000000U }, /* UCHE_WRITE_THRU_BASE_HI */
        { 0x08c1U, 0x01040100U }, /* CP_ROQ_THRESHOLDS_1 */
        { 0x08c2U, 0x01000080U }, /* CP_ROQ_THRESHOLDS_2 */
        { 0x08c3U, 0x00000020U }, /* CP_MEM_POOL_SIZE */
        { 0xf803U, 0x00000000U }, /* RBBM_SECVID_TSB_CNTL */
    };
    for (unsigned i = 0; i < sizeof(kA650HwInit) / sizeof(kA650HwInit[0]); ++i) {
        if (kgsl_write32(&rt->mmio, kA650HwInit[i].reg, kA650HwInit[i].val)) {
            cleanupRuntime(rt);
            return kIOReturnIOError;
        }
    }

    /* 5. Attach 4-ring preemptive DaguTurnipRings & release SQE. */
    const DaguA650RingIo ring_io = { &rt->mmio, kgsl_write32, kgsl_read32, kgsl_barrier, kgsl_publish, kgsl_acquire };
    st = rt->rings->attach(ring_io, ring_bufs, memptrs_bufs, record_bufs, smmu_info_buf, root_ttbr0, kA650SmmuAsid);
    if (st != kIOReturnSuccess) { cleanupRuntime(rt); return st; }

    if (kgsl_write32(&rt->mmio, 0x0830U, static_cast<uint32_t>(rt->sqe_range.iova)) ||
        kgsl_write32(&rt->mmio, 0x0831U, static_cast<uint32_t>(rt->sqe_range.iova >> 32)) ||
        kgsl_write32(&rt->mmio, 0x0838U, 1U) ||
        kgsl_barrier(&rt->mmio)) {
        cleanupRuntime(rt);
        return kIOReturnIOError;
    }

    /* 6. Create & register IOKit accelerator service with TurnipMetal plugin properties. */
    rt->service = new DaguTurnipGpuService;
    if (!rt->service || !rt->service->init()) {
        cleanupRuntime(rt);
        return kIOReturnNoMemory;
    }
    IOService *root = IOService::getPlatform();
    if (root && !rt->service->attach(root)) {
        cleanupRuntime(rt);
        return kIOReturnNoResources;
    }
    rt->service->setName("AGXAccelerator");
    rt->service->setProperty("MetalPluginName", "TurnipMetal");
    rt->service->setProperty("MetalPluginClassName", "TurnipMetalDevice");
    rt->service->setProperty("IOGLBundleName", "AppleMetalOpenGLRenderer");
    rt->service->setProperty("gpu-core-count", 3ULL, 32U);
    rt->service->setProperty("dagu-gpu-driver", "turnip");

    /* 7. Start TurnipMetalCore GpuDevice with Adreno 650 hardware parameters (8 GB RAM tuned). */
    GpuDeviceConfig cfg{};
    cfg.rings = rt->rings;
    cfg.space = rt->space;
    cfg.power = { rt, power_acquire, power_release, power_awake, power_placed,
                  power_polled, power_ring_failed, power_log };
    cfg.info.chip_id          = 0x06050002U;             /* Adreno 650v2 (SM8250-AC) */
    cfg.info.flags            = GpuInfoCached;           /* No hardware ray tracing unit on A650 */
    cfg.info.gmem_base        = 0x01000000ULL;
    cfg.info.uche_trap_base   = 0x1FC00000ULL;
    cfg.info.gmem_bytes       = 3U * 1024U * 1024U;      /* 3 MiB GMEM on Adreno 650 */
    cfg.info.highest_bank_bit = 16U;
    cfg.info.ubwc_swizzle     = 6U;
    cfg.info.ubwc_version     = 4U;
    cfg.info.macrotile_mode   = 1U;
    cfg.info.cores            = 3U;                      /* 3 SPs on Adreno 650 */
    cfg.info.max_bo_bytes     = 512ULL * 1024U * 1024U;  /* 512 MiB max single BO on 8 GB SKU */
    cfg.info.budget_bytes     = 3ULL * 1024U * 1024U * 1024U; /* 3 GiB working set budget */
    cfg.output_bits           = kA650OutputBits;
    cfg.render_reserve        = 512ULL * 1024U * 1024U;  /* 512 MiB reserved for WindowServer */

    st = GpuStart(rt->device, rt->service, cfg);
    if (st != kIOReturnSuccess) {
        if (root) rt->service->detach(root);
        cleanupRuntime(rt);
        return st;
    }

    /* Seed GPU/CPU clock pair from RBBM_ALWAYSON_COUNTER & mach_absolute_time. */
    const uint64_t gpu_ticks = readA650AlwaysOnCounter(&rt->mmio);
    const uint64_t cpu_abs = GpuNow();
    rt->device->setClock(gpu_ticks, cpu_abs);

    rt->service->registerService();
    rt->started = true;
    g_turnip = rt;
    IOLog("DaguTurnipA650: started TurnipMetalCore on Adreno 650 (chip=0x06050002, 3 MiB GMEM, 4 rings, 39b/36b SMMU)\n");
    return kIOReturnSuccess;
}

extern "C" void
DaguTurnipA650HandleIrq(void)
{
    DaguTurnipRuntime *rt = g_turnip;
    if (!rt || !rt->started || !rt->device) return;
    rt->device->completed();
    rt->device->retired();
}

extern "C" void
DaguTurnipA650Tick(void)
{
    DaguTurnipRuntime *rt = g_turnip;
    if (!rt || !rt->started || !rt->device) return;
    rt->device->tick();
}

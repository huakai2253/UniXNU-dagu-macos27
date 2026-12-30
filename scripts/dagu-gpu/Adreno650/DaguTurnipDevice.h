/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* Adreno 650 (SM8250-AC, Xiaomi Pad 5 Pro 12.4 / dagu) TurnipMetal kernel bridge.
 *
 * Connects TurnipMetalCore (GpuDevice / GpuSpace / GpuScheduler / AGXDeviceUserClient)
 * to Adreno 650 hardware via GpuHardware.h (DaguTurnipRings, ArmSmmu4K walker, A650 GMU power)
 * and publishes MetalPluginName = "TurnipMetal", MetalPluginClassName = "TurnipMetalDevice".
 *
 * Selected by boot-arg `dagu-gpu-driver=turnip` (default `legacy` keeps NativeAdrenoA650StartAndPublish). */
#ifndef DAGU_TURNIP_DEVICE_H
#define DAGU_TURNIP_DEVICE_H

#include <IOKit/IOTypes.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct DaguTurnipPowerHooks {
    void *cookie;
    IOReturn (*acquire)(void *cookie);
    void     (*release)(void *cookie);
    bool     (*awake)(void *cookie);
    void     (*placed)(void *cookie);
    bool     (*polled)(void *cookie);
    void     (*ring_failed)(void *cookie);
    void     (*log)(const char *line);
};

/* Starts Adreno 650 CP + ArmSmmu4K paged space + 4-ring DaguTurnipRings + TurnipMetalCore
 * GpuDevice/AGXDeviceUserClient and publishes the IOKit accelerator service. */
IOReturn DaguTurnipA650StartAndPublish(
    volatile uint8_t *kgsl_virt, size_t kgsl_bytes,
    volatile uint8_t *smmu_virt, size_t smmu_bytes,
    const uint8_t *sqe_fw, size_t sqe_bytes,
    const struct DaguTurnipPowerHooks *power_hooks);

/* Forward hardware fence IRQ and periodic 1 Hz watchdog/sweeper tick to TurnipMetalCore. */
void DaguTurnipA650HandleIrq(void);
void DaguTurnipA650Tick(void);

#ifdef __cplusplus
}
#endif

#endif

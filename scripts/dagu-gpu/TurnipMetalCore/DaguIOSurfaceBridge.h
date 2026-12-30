/* SPDX-License-Identifier: MIT */
/* Runtime symbol bridge to prelinked com.apple.iokit.IOSurface for static XNU builds.
 *
 * When TurnipMetalCore is statically archived into mach.development.bcm2837 before
 * XnuPrelink runs, IOSurface.kext's C++ methods are not yet present in the core kernel
 * link unit. This bridge resolves them once at runtime from com.apple.iokit.IOSurface's
 * Mach-O LC_SYMTAB (via XNU's kmod list), keeping core kernel linking 100% clean across
 * macOS 27.3 / 27.3.1 (26C91) builds without hardcoding release-specific addresses. */
#ifndef DAGU_IOSURFACE_BRIDGE_H
#define DAGU_IOSURFACE_BRIDGE_H
#include <IOKit/IOTypes.h>
#include <stdint.h>
#include <sys/kernel_types.h>

class OSObject;
class IOMemoryDescriptor;
class IOSurfaceDeviceCache;
class IOSurfaceSharedEvent;

using DaguDeviceCacheControlFn = void (*)(void *accelerator, IOSurfaceDeviceCache *,
                                          unsigned operation, unsigned long long, unsigned long long);

struct DaguIOSurfaceSymbols {
    OSObject           *(*root_lookup)(OSObject *root, uint32_t id, task_t);
    IOReturn            (*root_copy_port)(OSObject *root, task_t, OSObject *surface, uint32_t *name);
    IOMemoryDescriptor *(*surface_memory)(const OSObject *);
    uint64_t            (*surface_offset)(const OSObject *);
    uint64_t            (*surface_bytes)(const OSObject *);
    IOSurfaceDeviceCache *(*surface_device_cache)(OSObject *surface, void *accelerator, unsigned buffer, unsigned plane);
    void                (*cache_set_control)(IOSurfaceDeviceCache *, void *context, DaguDeviceCacheControlFn);
    int                 (*cache_set_current)(IOSurfaceDeviceCache *);
    void                (*cache_memory_valid)(IOSurfaceDeviceCache *, bool flush);
    void                (*event_signal)(IOSurfaceSharedEvent *, uint64_t value);
};

/* Resolves (once) and returns the symbol table; individual fields may be null if
 * com.apple.iokit.IOSurface is not loaded yet. */
const DaguIOSurfaceSymbols *DaguIOSurfaceBridgeResolve(void);

#endif

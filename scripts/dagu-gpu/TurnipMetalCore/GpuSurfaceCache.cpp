/* SPDX-License-Identifier: MIT */
#include "GpuSurfaceCache.h"
#include <libkern/c++/OSObject.h>

#ifdef GPU_HOST_TEST
class IOSurfaceDeviceCache;
class IOSurfaceSharedEvent;
using DeviceCacheControl=void (*)(void *accelerator,IOSurfaceDeviceCache *,unsigned operation,unsigned long long,unsigned long long);
IOSurfaceDeviceCache *cacheOf(OSObject *surface,void *accelerator,unsigned buffer,unsigned plane) __asm("__ZN9IOSurface25deviceCacheForAcceleratorEPvjj");
void cacheSetControl(IOSurfaceDeviceCache *,void *context,DeviceCacheControl) __asm("__ZN20IOSurfaceDeviceCache14setControlFuncEPvPFvS0_PS_jyyE");
int cacheSetCurrent(IOSurfaceDeviceCache *) __asm("__ZN20IOSurfaceDeviceCache10setCurrentEv");
void cacheMemoryValid(IOSurfaceDeviceCache *,bool flush) __asm("__ZN20IOSurfaceDeviceCache20processorDataUpdatedEb");
void eventSignal(IOSurfaceSharedEvent *,uint64_t value) __asm("__ZN20IOSurfaceSharedEvent15signalCompletedEy");
#else
#include "DaguIOSurfaceBridge.h"
using DeviceCacheControl = DaguDeviceCacheControlFn;
#if defined(__has_feature) && __has_feature(ptrauth_calls)
static_assert(__builtin_ptrauth_type_discriminator(DeviceCacheControl)==0xf8d7,"IOSurfaceDeviceCache::wait authenticates the pointer with it");
#endif
#endif

enum : unsigned {CacheWait=2,CacheRelease=3,CacheSignal=9};
struct CacheSignalRequest {uint64_t operation,value;IOSurfaceSharedEvent *event;IOReturn result;};

namespace {
GpuDevice *gDevice;
void *gAccelerator;

void control(void *,IOSurfaceDeviceCache *cache,unsigned operation,unsigned long long argument,unsigned long long)
{
    GpuRun run{};
    if(operation==CacheWait)gDevice->waitSurface(cache,UINT64_MAX,&run);
    else if(operation==CacheRelease)reinterpret_cast<OSObject *>(cache)->release();
    else if(operation==CacheSignal) {
        auto *signal=reinterpret_cast<CacheSignalRequest *>(argument);
        signal->result=gDevice->waitSurface(cache,UINT64_MAX,&run);
#ifdef GPU_HOST_TEST
        if(!signal->result)eventSignal(signal->event,signal->value);
#else
        const DaguIOSurfaceSymbols *s=DaguIOSurfaceBridgeResolve();
        if(!signal->result && s && s->event_signal)s->event_signal(signal->event,signal->value);
#endif
    }
}
void *watch(void *surface)
{
#ifdef GPU_HOST_TEST
    IOSurfaceDeviceCache *cache=cacheOf(static_cast<OSObject *>(surface),gAccelerator,1,0);   /* buffer 0 is the CPU's */
    if(cache)cacheSetControl(cache,gDevice,control);
    return cache;
#else
    const DaguIOSurfaceSymbols *s=DaguIOSurfaceBridgeResolve();
    if(!s || !s->surface_device_cache || !s->cache_set_control)return nullptr;
    IOSurfaceDeviceCache *cache=s->surface_device_cache(static_cast<OSObject *>(surface),gAccelerator,1,0);
    if(cache)s->cache_set_control(cache,gDevice,control);
    return cache;
#endif
}
void written(void *watch)
{
    auto *cache=static_cast<IOSurfaceDeviceCache *>(watch);
#ifdef GPU_HOST_TEST
    cacheSetCurrent(cache);
    cacheMemoryValid(cache,false);
#else
    const DaguIOSurfaceSymbols *s=DaguIOSurfaceBridgeResolve();
    if(!s || !s->cache_set_current || !s->cache_memory_valid)return;
    s->cache_set_current(cache);
    s->cache_memory_valid(cache,false);
#endif
}
void done(void *surface,void *watch)
{
    if(watch)static_cast<OSObject *>(watch)->release();
    static_cast<OSObject *>(surface)->release();
}
}

void GpuSurfaceCachesStart(GpuDevice *device,void *accelerator,GpuServices *services)
{
    gDevice=device;gAccelerator=accelerator;
    services->surface_watch=watch;services->surface_written=written;services->surface_done=done;
}

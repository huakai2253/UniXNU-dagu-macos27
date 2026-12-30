// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef HOST_XNU_IOKIT_IOMEMORYDESCRIPTOR_H
#define HOST_XNU_IOKIT_IOMEMORYDESCRIPTOR_H
#include <stdint.h>
#include <stddef.h>
#include <string.h>
typedef uint64_t IOPhysicalAddress;
typedef size_t   IOByteCount;
typedef uint32_t IODirection;
typedef uint32_t IOOptionBits;
enum { kIODirectionOut = 2U, kIODirectionInOut = 3U, kIOMapInhibitCache = 0x400U };

class IOMemoryMap {
    uintptr_t va_ = 0;
    bool      owned_ = false;
public:
    explicit IOMemoryMap(uintptr_t va = 0, bool owned = false) : va_(va), owned_(owned) {}
    uintptr_t getVirtualAddress() const { return va_; }
    void release() { if (owned_) delete this; }
};

class IOMemoryDescriptor {
    uint8_t  buf_[128] = {};
    uint8_t *phys_backing_ = nullptr;
    size_t   len_ = 0;
    bool     owned_ = true;
public:
    static IOMemoryDescriptor *withPhysicalAddress(IOPhysicalAddress phys, IOByteCount length, IODirection) {
        if (!phys || !length) return nullptr;
        /* Persistent static pool for kernel-lifetime MMIO windows (zero ASan leak on exit). */
        static IOMemoryDescriptor s_descs[64];
        static uint8_t            s_pages[64][4096];
        static uint32_t           s_next = 0U;
        uint32_t slot = s_next++ % 64U;
        IOMemoryDescriptor *d = &s_descs[slot];
        memset(s_pages[slot], 0, sizeof(s_pages[slot]));
        d->phys_backing_ = s_pages[slot];
        d->len_ = (length <= sizeof(s_pages[slot])) ? static_cast<size_t>(length) : sizeof(s_pages[slot]);
        d->owned_ = false;
        return d;
    }
    static IOMemoryDescriptor *withAddress(void *addr, IOByteCount length, IODirection) {
        auto *d = new IOMemoryDescriptor();
        d->len_ = (length <= sizeof(d->buf_)) ? length : sizeof(d->buf_);
        if (addr && d->len_) memcpy(d->buf_, addr, d->len_);
        d->owned_ = true;
        return d;
    }
    IOMemoryMap *map(IOOptionBits = 0) {
        uintptr_t va = phys_backing_ ? reinterpret_cast<uintptr_t>(phys_backing_)
                                     : reinterpret_cast<uintptr_t>(buf_);
        if (!owned_) {
            static IOMemoryMap s_maps[64];
            static uint32_t    s_mnext = 0U;
            uint32_t slot = s_mnext++ % 64U;
            s_maps[slot] = IOMemoryMap(va, false);
            return &s_maps[slot];
        }
        return new IOMemoryMap(va, true);
    }
    const void *getBytesNoCopy() const { return phys_backing_ ? phys_backing_ : buf_; }
    IOByteCount getLength() const { return len_; }
    void release() { if (owned_) delete this; }
};
#endif

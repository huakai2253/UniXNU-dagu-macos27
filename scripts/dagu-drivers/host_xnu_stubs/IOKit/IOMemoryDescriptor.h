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
public:
    uintptr_t getVirtualAddress() const { return 0; }
    void release() { delete this; }
};

class IOMemoryDescriptor {
    uint8_t buf_[128] = {};
    size_t  len_ = 0;
public:
    static IOMemoryDescriptor *withPhysicalAddress(IOPhysicalAddress, IOByteCount, IODirection) { return nullptr; }
    static IOMemoryDescriptor *withAddress(void *addr, IOByteCount length, IODirection) {
        auto *d = new IOMemoryDescriptor();
        d->len_ = (length <= sizeof(d->buf_)) ? length : sizeof(d->buf_);
        if (addr && d->len_) memcpy(d->buf_, addr, d->len_);
        return d;
    }
    IOMemoryMap *map(IOOptionBits = 0) { return nullptr; }
    const void *getBytesNoCopy() const { return buf_; }
    IOByteCount getLength() const { return len_; }
    void release() { delete this; }
};
#endif

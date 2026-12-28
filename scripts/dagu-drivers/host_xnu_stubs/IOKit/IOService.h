// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef HOST_XNU_IOKIT_IOSERVICE_H
#define HOST_XNU_IOKIT_IOSERVICE_H
#include <stdint.h>
typedef int32_t IOReturn;
enum { kIOReturnSuccess = 0, kIOReturnError = -1, kIOReturnNoMemory = -2 };
class OSObject {
public:
    virtual ~OSObject() = default;
    virtual void release() {}
};
class IOService : public OSObject {
public:
    static IOService *getResourceService() { return nullptr; }
    virtual bool start(IOService *provider) { (void)provider; return true; }
    virtual void stop(IOService *provider) { (void)provider; }
};
#endif

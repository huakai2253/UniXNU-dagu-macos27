// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef HOST_XNU_IOKIT_IOWORKLOOP_H
#define HOST_XNU_IOKIT_IOWORKLOOP_H
#include <IOKit/IOService.h>
class IOEventSource : public OSObject {};
class IOWorkLoop : public OSObject {
    IOEventSource *attached_ = nullptr;
public:
    static IOWorkLoop *workLoop() { return new IOWorkLoop(); }
    IOReturn addEventSource(IOEventSource *es) { attached_ = es; return kIOReturnSuccess; }
    IOReturn removeEventSource(IOEventSource *es) { if (attached_ == es) attached_ = nullptr; return kIOReturnSuccess; }
    void release() override { delete this; }
};
#endif

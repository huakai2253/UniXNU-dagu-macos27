// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef HOST_XNU_IOKIT_IOTIMEREVENTSOURCE_H
#define HOST_XNU_IOKIT_IOTIMEREVENTSOURCE_H
#include <IOKit/IOWorkLoop.h>
class IOTimerEventSource : public IOEventSource {
public:
    typedef void (*Action)(OSObject *owner, IOTimerEventSource *sender);
private:
    OSObject *owner_ = nullptr;
    Action    action_ = nullptr;
    uint32_t  timeout_us_ = 0;
    bool      armed_ = false;
public:
    static IOTimerEventSource *timerEventSource(OSObject *owner, Action action) {
        auto *t = new IOTimerEventSource();
        t->owner_ = owner;
        t->action_ = action;
        return t;
    }
    IOReturn setTimeoutUS(uint32_t us) { timeout_us_ = us; armed_ = true; return kIOReturnSuccess; }
    void cancelTimeout() { armed_ = false; }
    uint32_t lastTimeoutUS() const { return timeout_us_; }
    bool isArmed() const { return armed_; }
    void fireForTest() { if (armed_ && action_) { armed_ = false; action_(owner_, this); } }
    void release() override { delete this; }
};
#endif

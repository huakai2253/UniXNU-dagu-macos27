// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef HOST_XNU_IOKIT_HID_IOHIDDEVICE_H
#define HOST_XNU_IOKIT_HID_IOHIDDEVICE_H
#include <IOKit/IOService.h>
#include <IOKit/IOMemoryDescriptor.h>
class IOHIDDevice : public IOService {
    uint32_t reports_handled_ = 0;
    uint8_t  last_report_[128] = {};
    size_t   last_report_len_ = 0;
public:
    virtual IOReturn newReportDescriptor(IOMemoryDescriptor **descriptor) const = 0;
    virtual IOReturn handleReport(IOMemoryDescriptor *report, uint32_t reportType = 0, IOOptionBits options = 0) {
        (void)reportType; (void)options;
        if (!report) return kIOReturnError;
        last_report_len_ = report->getLength();
        if (last_report_len_ > sizeof(last_report_)) last_report_len_ = sizeof(last_report_);
        if (last_report_len_) memcpy(last_report_, report->getBytesNoCopy(), last_report_len_);
        reports_handled_++;
        return kIOReturnSuccess;
    }
    uint32_t hostReportsHandled() const { return reports_handled_; }
    size_t hostLastReportLen() const { return last_report_len_; }
    const uint8_t *hostLastReport() const { return last_report_; }
};
#endif

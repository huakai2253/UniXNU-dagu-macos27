// SPDX-License-Identifier: BSD-2-Clause-Patent
/* Host-only XNU IOKit stub header for compiling & running DaguBoardDrivers.cpp on Linux/WSL2. */
#ifndef HOST_XNU_IOKIT_IOLIB_H
#define HOST_XNU_IOKIT_IOLIB_H
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#ifdef __cplusplus
extern "C" {
#endif
static inline void IOLog(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
}
static inline void IODelay(unsigned us) { (void)us; }
static inline void IOSleep(unsigned ms) { (void)ms; }
#ifdef __cplusplus
}
#endif
#endif

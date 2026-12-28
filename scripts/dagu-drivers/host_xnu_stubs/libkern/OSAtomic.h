// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef HOST_XNU_LIBKERN_OSATOMIC_H
#define HOST_XNU_LIBKERN_OSATOMIC_H
#include <stdint.h>
/* Matches real XNU <libkern/OSAtomic.h>: OSCompareAndSwap(UInt32, UInt32, volatile UInt32 *) */
static inline bool OSCompareAndSwap(uint32_t oldValue, uint32_t newValue, volatile uint32_t *address) {
    return __atomic_compare_exchange_n(address, &oldValue, newValue, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
#endif

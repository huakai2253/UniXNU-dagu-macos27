// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC) macOS Thermal Pressure Daemon (dagu-thermald).
 *
 * Pattern adapted from yzddmr6/onepluspad-2pro-macos userland/thermald:
 *   Event-driven on macOS via IOServiceAddMatchingNotification + IOServiceAddInterestNotification
 *   on "DaguBoardDrivers" (`DaguDieTempMilliC`), zero timer polling wakeups when idle.
 *   Maps SM8250 TSENS die temperature (milli-Celsius) to Apple's OSThermalPressureLevel
 *   with 3 C anti-flap hysteresis and posts `com.apple.system.thermalpressurelevel` via <notify.h>.
 */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/IOMessage.h>
#include <notify.h>
#include <unistd.h>
#endif

#include "DaguDynamicScheduler.h"

#define DAGU_THERMAL_NOTIFY_NAME "com.apple.system.thermalpressurelevel"
#define DAGU_IOKIT_SVC_NAME      "DaguBoardDrivers"
#define DAGU_TEMP_PROP_NAME      "DaguDieTempMilliC"
#define DAGU_THERMAL_HYST_MC     3000 /* 3.0 C hysteresis before stepping pressure level down */

typedef struct dagu_thermald_state {
    dagu_thermal_pressure_t current_level;
    uint32_t                posts;
} dagu_thermald_state_t;

/* Compute next OSThermalPressureLevel with 3 C downward hysteresis (instant upward reaction) */
static dagu_thermal_pressure_t
dagu_thermald_eval(dagu_thermald_state_t *st, int32_t temp_mc, int *should_post)
{
    dagu_thermal_pressure_t raw = dagu_thermal_pressure_from_mc(temp_mc);
    dagu_thermal_pressure_t next = st->current_level;

    if (raw > st->current_level) {
        next = raw; /* Immediate upward protection */
    } else if (raw < st->current_level) {
        /* Require temperature to cool 3 C below the current level's entry threshold */
        int32_t cur_thresh =
            (st->current_level == DAGU_THERM_PRESSURE_SLEEPING) ? DAGU_THERM_HARD_CAP_MC :
            (st->current_level == DAGU_THERM_PRESSURE_TRAPPING) ? DAGU_THERM_MED_CAP_MC :
            (st->current_level == DAGU_THERM_PRESSURE_HEAVY)    ? DAGU_THERM_SOFT_CAP_MC :
                                                                  DAGU_THERM_MOD_CAP_MC;
        if (temp_mc <= cur_thresh - DAGU_THERMAL_HYST_MC) {
            next = raw;
        }
    }

    if (next != st->current_level) {
        st->current_level = next;
        st->posts++;
        if (should_post) *should_post = 1;
    } else {
        if (should_post) *should_post = 0;
    }
    return st->current_level;
}

static int
read_temp_from_file(const char *path, int32_t *out_mc)
{
    FILE *fp = fopen(path, "r");
    if (!fp) return -1;
    long v = 0;
    int ok = (fscanf(fp, "%ld", &v) == 1);
    fclose(fp);
    if (!ok || v < -20000 || v > 150000) return -2;
    *out_mc = (int32_t)v;
    return 0;
}

#if defined(__APPLE__)
static IONotificationPortRef g_port = NULL;
static io_service_t          g_svc = 0;
static io_object_t           g_interest = 0;
static int                   g_notify_token = 0;
static dagu_thermald_state_t g_state = { DAGU_THERM_PRESSURE_NOMINAL, 0U };

static int
read_temp_from_service(io_service_t svc, int32_t *out_mc)
{
    if (!svc) return -1;
    CFTypeRef prop = IORegistryEntryCreateCFProperty(svc, CFSTR("DaguDieTempMilliC"), kCFAllocatorDefault, 0);
    if (!prop) return -2;
    int64_t val = 0;
    int ok = (CFGetTypeID(prop) == CFNumberGetTypeID() &&
              CFNumberGetValue((CFNumberRef)prop, kCFNumberSInt64Type, &val)) ? 1 : 0;
    CFRelease(prop);
    if (!ok || val < -20000 || val > 150000) return -3;
    *out_mc = (int32_t)val;
    return 0;
}

static void
sync_from_service(io_service_t svc)
{
    int32_t temp_mc = 0;
    if (read_temp_from_service(svc, &temp_mc) != 0) return;
    int post = 0;
    dagu_thermal_pressure_t lv = dagu_thermald_eval(&g_state, temp_mc, &post);
    if (post) {
        notify_set_state(g_notify_token, (uint64_t)lv);
        notify_post(DAGU_THERMAL_NOTIFY_NAME);
    }
}

static void
on_service_interest(void *refcon, io_service_t svc, uint32_t msg_type, void *msg_arg)
{
    (void)refcon; (void)msg_arg;
    if (msg_type == kIOMessageServicePropertyChange) {
        sync_from_service(svc);
    } else if (msg_type == kIOMessageServiceIsTerminated) {
        if (g_interest) { IOObjectRelease(g_interest); g_interest = 0; }
        if (g_svc)      { IOObjectRelease(g_svc);      g_svc = 0;      }
    }
}

static void
on_service_matched(void *refcon, io_iterator_t iter)
{
    (void)refcon;
    io_service_t svc;
    while ((svc = IOIteratorNext(iter)) != 0) {
        if (g_interest) { IOObjectRelease(g_interest); g_interest = 0; }
        if (g_svc)      { IOObjectRelease(g_svc);      g_svc = 0;      }
        g_svc = svc;
        if (g_port) {
            kern_return_t kr = IOServiceAddInterestNotification(g_port, g_svc, kIOGeneralInterest,
                                                                on_service_interest, NULL, &g_interest);
            if (kr != KERN_SUCCESS) {
                fprintf(stderr, "dagu-thermald: IOServiceAddInterestNotification failed (kr=0x%x)\n", (unsigned)kr);
                g_interest = 0;
            }
        }
        sync_from_service(g_svc);
    }
}
#endif

static int
run_self_test(void)
{
    dagu_thermald_state_t st = { DAGU_THERM_PRESSURE_NOMINAL, 0U };
    int post = 0;

    if (dagu_thermald_eval(&st, 55000, &post) != DAGU_THERM_PRESSURE_NOMINAL || post != 0) return 1;
    if (dagu_thermald_eval(&st, 72000, &post) != DAGU_THERM_PRESSURE_MODERATE || post != 1) return 2;
    if (dagu_thermald_eval(&st, 80000, &post) != DAGU_THERM_PRESSURE_HEAVY || post != 1) return 3;
    if (dagu_thermald_eval(&st, 87000, &post) != DAGU_THERM_PRESSURE_TRAPPING || post != 1) return 4;
    /* Small 1 C dip to 84 C must NOT flap down due to 3 C hysteresis */
    if (dagu_thermald_eval(&st, 84000, &post) != DAGU_THERM_PRESSURE_TRAPPING || post != 0) return 5;
    /* Cooling to 62 C cleanly recovers back to Nominal */
    if (dagu_thermald_eval(&st, 62000, &post) != DAGU_THERM_PRESSURE_NOMINAL || post != 1) return 6;
    if (st.posts != 4U) return 7;

    printf("PASS: dagu-thermald self-test (Nominal->Moderate->Heavy->Trapping->Hysteresis->Nominal, posts=%u)\n", st.posts);
    return 0;
}

int
main(int argc, char **argv)
{
    const char *temp_file = NULL;
    int once = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--self-test") == 0) {
            return run_self_test();
        } else if (strcmp(argv[i], "--temp-file") == 0 && i + 1 < argc) {
            temp_file = argv[++i];
        } else if (strcmp(argv[i], "--once") == 0) {
            once = 1;
        }
    }

    if (temp_file && once) {
        int32_t temp_mc = 0;
        if (read_temp_from_file(temp_file, &temp_mc) != 0) {
            fprintf(stderr, "dagu-thermald: failed reading temperature from %s\n", temp_file);
            return 2;
        }
        dagu_thermald_state_t st = { DAGU_THERM_PRESSURE_NOMINAL, 0U };
        int post = 0;
        dagu_thermal_pressure_t lv = dagu_thermald_eval(&st, temp_mc, &post);
        printf("dagu-thermald: temp=%dmC pressure=%u post=%d\n", temp_mc, (unsigned)lv, post);
        return 0;
    }

#if defined(__APPLE__)
    if (notify_register_check(DAGU_THERMAL_NOTIFY_NAME, &g_notify_token) != NOTIFY_STATUS_OK) {
        return 1;
    }

    if (once) {
        io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceNameMatching(DAGU_IOKIT_SVC_NAME));
        if (!svc) {
            fprintf(stderr, "dagu-thermald: %s service not found in IORegistry\n", DAGU_IOKIT_SVC_NAME);
            notify_cancel(g_notify_token);
            return 1;
        }
        int32_t temp_mc = 0;
        int ok = (read_temp_from_service(svc, &temp_mc) == 0);
        if (ok) {
            int post = 0;
            dagu_thermal_pressure_t lv = dagu_thermald_eval(&g_state, temp_mc, &post);
            notify_set_state(g_notify_token, (uint64_t)lv);
            notify_post(DAGU_THERMAL_NOTIFY_NAME);
        } else {
            fprintf(stderr, "dagu-thermald: failed reading %s from %s\n", DAGU_TEMP_PROP_NAME, DAGU_IOKIT_SVC_NAME);
        }
        IOObjectRelease(svc);
        notify_cancel(g_notify_token);
        return ok ? 0 : 1;
    }

    notify_set_state(g_notify_token, (uint64_t)g_state.current_level);
    notify_post(DAGU_THERMAL_NOTIFY_NAME);

    g_port = IONotificationPortCreate(kIOMainPortDefault);
    if (!g_port) {
        notify_cancel(g_notify_token);
        return 1;
    }
    CFRunLoopAddSource(CFRunLoopGetCurrent(), IONotificationPortGetRunLoopSource(g_port), kCFRunLoopDefaultMode);
    io_iterator_t iter = 0;
    int exit_rc = 0;
    if (IOServiceAddMatchingNotification(g_port, kIOFirstPublishNotification,
                                         IOServiceNameMatching(DAGU_IOKIT_SVC_NAME),
                                         on_service_matched, NULL, &iter) == KERN_SUCCESS) {
        on_service_matched(NULL, iter);
        CFRunLoopRun();
        IOObjectRelease(iter);
    } else {
        /* Avoid tight launchd KeepAlive respawn loops if IOKit notification setup fails */
        sleep(5);
        exit_rc = 1;
    }
    IONotificationPortDestroy(g_port);
    notify_cancel(g_notify_token);
    return exit_rc;
#else
    return run_self_test();
#endif
}

// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC) Userspace Firmware Delivery LaunchDaemon.
 *
 * Pattern adapted from yzddmr6/onepluspad-2pro-macos userland/firmware-loader:
 *   Reads board firmware blobs from /Library/Firmware/dagu/ (or --dir) after rootfs mount,
 *   validates binary headers & DAGUBTFW FNV-1a integrity, and delivers them to the kernel
 *   driver hub ("DaguBoardDrivers") via event-driven IOServiceAddMatchingNotification +
 *   IORegistryEntrySetCFProperty (zero boot-time race condition, accepts kIOReturnExclusiveAccess).
 *
 * Builds both on macOS (clang -framework IOKit -framework CoreFoundation) and on Linux/WSL2
 * for offline self-testing against real out/dagu-bt-firmware.bin.
 */
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#endif

#include "DaguGpuAdreno650.h"
#include "DaguWirelessQca6390.h"

#define DAGU_DEFAULT_FW_DIR   "/Library/Firmware/dagu"
#define DAGU_IOKIT_SVC_NAME   "DaguBoardDrivers"

static uint8_t *
read_entire_file(const char *path, size_t *out_len)
{
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return NULL; }
    long sz = ftell(fp);
    if (sz <= 0 || sz > 16 * 1024 * 1024) { fclose(fp); return NULL; }
    if (fseek(fp, 0, SEEK_SET) != 0) { fclose(fp); return NULL; }
    uint8_t *buf = (uint8_t *)malloc((size_t)sz);
    if (!buf) { fclose(fp); return NULL; }
    if (fread(buf, 1, (size_t)sz, fp) != (size_t)sz) {
        free(buf);
        fclose(fp);
        return NULL;
    }
    fclose(fp);
    *out_len = (size_t)sz;
    return buf;
}

typedef struct dagu_loaded_fw {
    uint8_t *gmu;       size_t gmu_len;
    uint8_t *sqe;       size_t sqe_len;
    uint8_t *zap;       size_t zap_len;
    uint8_t *bt_bundle; size_t bt_len;
} dagu_loaded_fw_t;

static void
free_loaded_fw(dagu_loaded_fw_t *f)
{
    free(f->gmu);
    free(f->sqe);
    free(f->zap);
    free(f->bt_bundle);
    memset(f, 0, sizeof(*f));
}

static int
load_and_validate_dir(const char *dir, const char *bt_override, dagu_loaded_fw_t *f)
{
    char path[512];
    memset(f, 0, sizeof(*f));

    if (dir && dir[0]) {
        snprintf(path, sizeof(path), "%s/a650_gmu.bin", dir);
        f->gmu = read_entire_file(path, &f->gmu_len);
        snprintf(path, sizeof(path), "%s/a650_sqe.fw", dir);
        f->sqe = read_entire_file(path, &f->sqe_len);
        snprintf(path, sizeof(path), "%s/a650_zap.mdt", dir);
        f->zap = read_entire_file(path, &f->zap_len);
        snprintf(path, sizeof(path), "%s/dagu-bt-firmware.bin", dir);
        f->bt_bundle = read_entire_file(path, &f->bt_len);
    }
    if (bt_override && bt_override[0]) {
        free(f->bt_bundle);
        f->bt_bundle = read_entire_file(bt_override, &f->bt_len);
    }

    int ok_count = 0;
    if (f->gmu && f->sqe) {
        dagu_gpu_fw_bundle_t b = { f->sqe, f->sqe_len, f->gmu, f->gmu_len, f->zap, f->zap_len };
        uint32_t sqe_ver = 0;
        int rc = dagu_gpu_validate_firmware(&b, &sqe_ver);
        if (rc != 0) {
            fprintf(stderr, "dagu-firmware-loader: invalid Adreno 650 firmware bundle (rc=%d)\n", rc);
            return -2;
        }
        fprintf(stderr, "dagu-firmware-loader: Adreno 650 FW OK (sqe=0x%08x gmu=%zuB zap=%zuB)\n",
                sqe_ver, f->gmu_len, f->zap_len);
        ok_count++;
    } else {
        /* Drop incomplete/unvalidated GPU blobs so partial files are never pushed to the kernel */
        free(f->gmu); f->gmu = NULL; f->gmu_len = 0;
        free(f->sqe); f->sqe = NULL; f->sqe_len = 0;
        free(f->zap); f->zap = NULL; f->zap_len = 0;
    }
    if (f->bt_bundle) {
        dagu_bt_bundle_view_t bv;
        int rc = dagu_bt_bundle_parse(f->bt_bundle, f->bt_len, &bv);
        if (rc != 0) {
            fprintf(stderr, "dagu-firmware-loader: invalid DAGUBTFW bundle (rc=%d)\n", rc);
            return -3;
        }
        fprintf(stderr, "dagu-firmware-loader: QCA6390 BT bundle OK (rp=%zuB nv=%zuB fnv1a=0x%08x)\n",
                bv.rampatch_len, bv.nvm_len, bv.fnv1a_32);
        ok_count++;
    }
    return ok_count > 0 ? 0 : -1;
}

#if defined(__APPLE__)
typedef struct dagu_delivery_ctx {
    const dagu_loaded_fw_t *fw;
    int                     finished;
    int                     rc;
} dagu_delivery_ctx_t;

static int
send_to_service(io_service_t svc, const dagu_loaded_fw_t *f)
{
    CFMutableDictionaryRef dict = CFDictionaryCreateMutable(kCFAllocatorDefault, 4,
                                                            &kCFTypeDictionaryKeyCallBacks,
                                                            &kCFTypeDictionaryValueCallBacks);
    if (!dict) return -2;

    struct { CFStringRef key; const uint8_t *buf; size_t len; } items[4] = {
        { CFSTR("a650_gmu.bin"),         f->gmu,       f->gmu_len },
        { CFSTR("a650_sqe.fw"),          f->sqe,       f->sqe_len },
        { CFSTR("a650_zap.mdt"),         f->zap,       f->zap_len },
        { CFSTR("dagu-bt-firmware.bin"), f->bt_bundle, f->bt_len  },
    };
    for (int i = 0; i < 4; i++) {
        if (!items[i].buf || !items[i].len) continue;
        CFDataRef d = CFDataCreate(kCFAllocatorDefault, items[i].buf, (CFIndex)items[i].len);
        if (d) {
            CFDictionarySetValue(dict, items[i].key, d);
            CFRelease(d);
        }
    }
    kern_return_t kr = IORegistryEntrySetCFProperty(svc, CFSTR("DaguFirmwareBundle"), dict);
    CFRelease(dict);
    fprintf(stderr, "dagu-firmware-loader: IOKit delivery kr=0x%x\n", (unsigned)kr);
    return (kr == KERN_SUCCESS || kr == kIOReturnExclusiveAccess) ? 0 : -3;
}

static void
on_board_matched(void *vctx, io_iterator_t iter)
{
    dagu_delivery_ctx_t *ctx = (dagu_delivery_ctx_t *)vctx;
    io_service_t svc;
    while ((svc = IOIteratorNext(iter)) != 0) {
        if (!ctx->finished) {
            ctx->rc = send_to_service(svc, ctx->fw);
            ctx->finished = 1;
        }
        IOObjectRelease(svc);
    }
    if (ctx->finished) CFRunLoopStop(CFRunLoopGetCurrent());
}

static int
deliver_to_iokit(const dagu_loaded_fw_t *f)
{
    IONotificationPortRef port = IONotificationPortCreate(kIOMainPortDefault);
    if (!port) return -1;
    CFRunLoopAddSource(CFRunLoopGetCurrent(), IONotificationPortGetRunLoopSource(port), kCFRunLoopDefaultMode);

    dagu_delivery_ctx_t ctx = { f, 0, -1 };
    io_iterator_t iter = 0;
    kern_return_t kr = IOServiceAddMatchingNotification(
        port, kIOFirstMatchNotification, IOServiceNameMatching(DAGU_IOKIT_SVC_NAME),
        on_board_matched, &ctx, &iter
    );
    if (kr == KERN_SUCCESS) {
        on_board_matched(&ctx, iter);
        if (!ctx.finished) {
            /* Wait up to 15 s for DaguBoardDrivers to register without hanging forever */
            (void)CFRunLoopRunInMode(kCFRunLoopDefaultMode, 15.0, false);
        }
        IOObjectRelease(iter);
    }
    IONotificationPortDestroy(port);
    return ctx.finished ? ctx.rc : -4;
}
#endif

int
main(int argc, char **argv)
{
    const char *dir = DAGU_DEFAULT_FW_DIR;
    const char *bt_path = NULL;
    int validate_only = 0;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--dir") == 0 && i + 1 < argc) { dir = argv[++i]; }
        else if (strcmp(argv[i], "--bt") == 0 && i + 1 < argc) { bt_path = argv[++i]; }
        else if (strcmp(argv[i], "--validate-only") == 0) { validate_only = 1; }
    }

    dagu_loaded_fw_t fw;
    int rc = load_and_validate_dir(dir, bt_path, &fw);
    if (rc != 0) {
        free_loaded_fw(&fw);
        return 1;
    }

#if defined(__APPLE__)
    if (!validate_only) {
        rc = deliver_to_iokit(&fw);
    }
#else
    (void)validate_only;
#endif
    free_loaded_fw(&fw);
    return rc == 0 ? 0 : 2;
}

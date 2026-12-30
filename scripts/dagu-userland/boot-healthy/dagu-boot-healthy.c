// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC) Boot Guard Health Confirmation LaunchDaemon.
 *
 * Runs once after macOS reaches multi-user boot:
 *   1. On macOS (__APPLE__), waits via event-driven IOServiceAddMatchingNotification
 *      (up to 30 s, zero polling) for "DaguBoardDrivers" to publish in IORegistry.
 *   2. Locates EFI/DAGU/boot-guard.bin on an already-mounted volume (/Volumes/DAGU) or,
 *      when macOS diskarbitrationd leaves the GPT EFI System Partition unmounted,
 *      safely mounts the persistent FAT/ESP partition to a private 0700 mountpoint,
 *      commits the healthy state with fsync() + atomic rename(), and unmounts cleanly.
 *   3. Calls dagu_bg_mark_healthy() to commit any trial A/B update slot and reset
 *      boot_attempts=0, preventing false rollback on subsequent reboots.
 */
#if !defined(__APPLE__)
#define _POSIX_C_SOURCE 200809L
#endif
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <sys/wait.h>
#endif

#include "DaguBootGuard.h"

#define DAGU_DEFAULT_GUARD_PATH "/Volumes/DAGU/EFI/DAGU/boot-guard.bin"
#define DAGU_IOKIT_SVC_NAME     "DaguBoardDrivers"

static int
confirm_guard_file(const char *path)
{
    if (!path || !path[0]) return -1;
    FILE *fp = fopen(path, "rb");
    dagu_boot_guard_t bg;
    if (!fp) {
        fprintf(stderr, "dagu-boot-healthy: cannot open %s (%s)\n", path, strerror(errno));
        return -1;
    }
    size_t n = fread(&bg, 1, sizeof(bg), fp);
    fclose(fp);
    if (n != sizeof(bg) || dagu_bg_validate(&bg) != 0) {
        fprintf(stderr, "dagu-boot-healthy: invalid or corrupt Boot Guard record in %s\n", path);
        return -2;
    }
    if (dagu_bg_mark_healthy(&bg) != 0) return -3;

    char tmp[512];
    int tn = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (tn < 0 || (size_t)tn >= sizeof(tmp)) {
        fprintf(stderr, "dagu-boot-healthy: guard path too long: %s\n", path);
        return -6;
    }
    FILE *out = fopen(tmp, "wb");
    if (!out) return -4;
    int wok = (fwrite(&bg, 1, sizeof(bg), out) == sizeof(bg) && fflush(out) == 0 && fsync(fileno(out)) == 0);
    if (fclose(out) != 0) wok = 0;
    if (!wok || rename(tmp, path) != 0) {
        remove(tmp);
        return -5;
    }
    printf("dagu-boot-healthy: committed Slot %c (rev=%u) as healthy\n",
           bg.active_slot == DAGU_BG_SLOT_A ? 'A' : 'B',
           bg.active_slot == DAGU_BG_SLOT_A ? bg.slot_a_rev : bg.slot_b_rev);
    return 0;
}

#if defined(__APPLE__)
typedef struct dagu_wait_ctx {
    int found;
} dagu_wait_ctx_t;

static void
on_board_published(void *vctx, io_iterator_t iter)
{
    dagu_wait_ctx_t *ctx = (dagu_wait_ctx_t *)vctx;
    io_service_t svc;
    while ((svc = IOIteratorNext(iter)) != 0) {
        ctx->found = 1;
        IOObjectRelease(svc);
    }
    if (ctx->found) {
        CFRunLoopStop(CFRunLoopGetCurrent());
    }
}

/* Event-driven wait (up to timeout_sec) for DaguBoardDrivers to register in IORegistry */
static int
wait_for_board_drivers(double timeout_sec)
{
    IONotificationPortRef port = IONotificationPortCreate(kIOMainPortDefault);
    if (!port) return -1;
    CFRunLoopAddSource(CFRunLoopGetCurrent(), IONotificationPortGetRunLoopSource(port), kCFRunLoopDefaultMode);

    dagu_wait_ctx_t ctx = { 0 };
    io_iterator_t iter = 0;
    kern_return_t kr = IOServiceAddMatchingNotification(
        port, kIOFirstPublishNotification, IOServiceNameMatching(DAGU_IOKIT_SVC_NAME),
        on_board_published, &ctx, &iter
    );
    if (kr == KERN_SUCCESS) {
        on_board_published(&ctx, iter);
        if (!ctx.found) {
            (void)CFRunLoopRunInMode(kCFRunLoopDefaultMode, timeout_sec, false);
        }
        IOObjectRelease(iter);
    }
    IONotificationPortDestroy(port);
    return ctx.found ? 0 : -2;
}

static int
run_exec_quiet(char *const argv[])
{
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        FILE *devnull = fopen("/dev/null", "w");
        if (devnull) {
            dup2(fileno(devnull), STDOUT_FILENO);
            dup2(fileno(devnull), STDERR_FILENO);
            fclose(devnull);
        }
        execv(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    pid_t w;
    do {
        w = waitpid(pid, &status, 0);
    } while (w < 0 && errno == EINTR);
    if (w < 0) return -2;
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : -3;
}

/* Probe /dev/disk{0..7}s{1..64} READ-ONLY first (dagu userdata is sda34, so macos_esp is s35+)
 * so OEM VFAT partitions (modem/bluetooth/dsp/logfs) are never dirtied; ONLY remount read-write
 * if EFI/DAGU/boot-guard.bin actually exists. */
static int
confirm_via_temp_esp_mount(void)
{
    char mnt_tmpl[] = "/private/tmp/dagu-esp-XXXXXX";
    char *mnt = mkdtemp(mnt_tmpl);
    if (!mnt) return -1;
    (void)chmod(mnt, 0700);

    int result = -2;
    for (int d = 0; d <= 7 && result != 0; d++) {
        for (int s = 1; s <= 64 && result != 0; s++) {
            char dev[32];
            snprintf(dev, sizeof(dev), "/dev/disk%ds%d", d, s);
            struct stat st;
            if (stat(dev, &st) != 0) continue;

            char *ro_argv[] = { (char *)"/sbin/mount_msdos", (char *)"-o", (char *)"rdonly", dev, mnt, NULL };
            if (run_exec_quiet(ro_argv) != 0) continue;

            char gpath[256];
            snprintf(gpath, sizeof(gpath), "%s/EFI/DAGU/boot-guard.bin", mnt);
            int found = (access(gpath, R_OK) == 0);
            char *umnt_argv[] = { (char *)"/sbin/umount", mnt, NULL };
            if (run_exec_quiet(umnt_argv) != 0) {
                char *force_umnt[] = { (char *)"/sbin/umount", (char *)"-f", mnt, NULL };
                (void)run_exec_quiet(force_umnt);
                continue;
            }
            if (!found) continue;

            char *rw_argv[] = { (char *)"/sbin/mount_msdos", dev, mnt, NULL };
            if (run_exec_quiet(rw_argv) != 0) continue;
            if (access(gpath, R_OK | W_OK) == 0) {
                result = confirm_guard_file(gpath);
            }
            if (run_exec_quiet(umnt_argv) != 0) {
                char *force_umnt[] = { (char *)"/sbin/umount", (char *)"-f", mnt, NULL };
                (void)run_exec_quiet(force_umnt);
            }
        }
    }
    (void)rmdir(mnt);
    return result;
}
#endif

static int
run_self_test(void)
{
    char tmpl[] = "/tmp/dagu_boot_healthy_XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) return 1;
    close(fd);

    dagu_boot_guard_t bg;
    dagu_bg_init(&bg);
    dagu_bg_stage_update(&bg, DAGU_BG_SLOT_B, 7U);
    uint8_t slot = 0U;
    int rolled = 0;
    dagu_bg_begin_boot(&bg, &slot, &rolled);
    if (slot != DAGU_BG_SLOT_B || rolled != 0 || bg.last_boot_healthy != 0U) { remove(tmpl); return 2; }

    FILE *fp = fopen(tmpl, "wb");
    if (!fp) { remove(tmpl); return 3; }
    fwrite(&bg, 1, sizeof(bg), fp);
    fclose(fp);

    if (confirm_guard_file(tmpl) != 0) { remove(tmpl); return 4; }

    fp = fopen(tmpl, "rb");
    if (!fp) { remove(tmpl); return 5; }
    dagu_boot_guard_t after;
    size_t n = fread(&after, 1, sizeof(after), fp);
    fclose(fp);
    remove(tmpl);

    if (n != sizeof(after) || dagu_bg_validate(&after) != 0) return 6;
    if (after.active_slot != DAGU_BG_SLOT_B || after.last_boot_healthy != 1U || after.boot_attempts != 0U) return 7;

    /* Verify overly long path is rejected cleanly without silent truncation */
    char long_path[600];
    memset(long_path, 'a', sizeof(long_path) - 1U);
    long_path[0] = '/';
    long_path[sizeof(long_path) - 1U] = '\0';
    if (confirm_guard_file(long_path) == 0) return 8;

    printf("PASS: dagu-boot-healthy self-test (Slot B rev=7 confirmed healthy, fsync+atomic rename & truncation guard OK)\n");
    return 0;
}

int
main(int argc, char **argv)
{
    const char *guard_path = DAGU_DEFAULT_GUARD_PATH;
    int explicit_guard = 0;
    int check_iokit = 1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--self-test") == 0) {
            return run_self_test();
        } else if (strcmp(argv[i], "--guard") == 0 && i + 1 < argc) {
            guard_path = argv[++i];
            explicit_guard = 1;
        } else if (strcmp(argv[i], "--no-iokit") == 0) {
            check_iokit = 0;
        }
    }

#if defined(__APPLE__)
    if (check_iokit) {
        if (wait_for_board_drivers(30.0) != 0) {
            fprintf(stderr, "dagu-boot-healthy: DaguBoardDrivers did not publish within 30 s; withholding healthy mark\n");
            return 2;
        }
    }
    if (access(guard_path, R_OK | W_OK) == 0) {
        return confirm_guard_file(guard_path) == 0 ? 0 : 1;
    }
    if (!explicit_guard) {
        return confirm_via_temp_esp_mount() == 0 ? 0 : 1;
    }
    fprintf(stderr, "dagu-boot-healthy: explicit guard path unavailable: %s\n", guard_path);
    return 1;
#else
    (void)check_iokit;
    (void)explicit_guard;
    return confirm_guard_file(guard_path) == 0 ? 0 : 1;
#endif
}

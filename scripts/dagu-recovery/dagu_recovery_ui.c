// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Xiaomi Pad 5 Pro 12.4 (dagu) Touch Graphical Recovery & Installer Executable.
 *
 * Modes:
 *   --self-test [--home-ppm path] [--storage-ppm path]
 *       Full ASan/UBSan verification of OEM Partition Guard, range/overflow protection,
 *       unmeasured-geometry safety block, measured 256 GB safe macOS layout, Boot Guard
 *       atomic persistence, pstore log loader, all 6 touch screens, and rollback.
 *   --fb /dev/fb0 [--touch /dev/input/eventX] [--esp /mnt/esp]
 *       Live Linux initramfs framebuffer + evdev touch UI loop wired to real:
 *         - <esp>/EFI/DAGU/boot-guard.bin (load + fsync atomic save on rollback/healthy)
 *         - /sys/block/<disk>/<part>/{start,size} (live userdata last_lba probe; 0 keeps write lock)
 *         - /sys/fs/pstore/console-ramoops-0 (real kernel panic log viewer)
 *         - /tmp/updates/<name>.daguupd via fork/exec dagu-updater.py (no shell injection)
 *         - real Linux sync() + reboot() / bootloader restart2
 */
#define _GNU_SOURCE
#include <errno.h>
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#if defined(__linux__)
#include <dirent.h>
#include <fcntl.h>
#include <limits.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/reboot.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <linux/reboot.h>
#endif

#include "DaguPartitionGuard.h"
#include "DaguRecoveryUi.h"

#define ASSERT_TRUE(c, m) do { if (!(c)) { fprintf(stderr, "FAIL: %s\n", (m)); return 1; } } while (0)

static int
write_ppm(const char *path, const uint32_t *bgrx, uint32_t w, uint32_t h)
{
    FILE *fp = fopen(path, "wb");
    if (!fp) return -1;
    fprintf(fp, "P6\n%u %u\n255\n", w, h);
    uint8_t *row = (uint8_t *)malloc((size_t)w * 3U);
    if (!row) { fclose(fp); return -2; }
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            uint32_t px = bgrx[(size_t)y * w + x];
            row[x * 3U + 0U] = (uint8_t)((px >> 16) & 0xFFU);
            row[x * 3U + 1U] = (uint8_t)((px >> 8) & 0xFFU);
            row[x * 3U + 2U] = (uint8_t)(px & 0xFFU);
        }
        fwrite(row, 1, (size_t)w * 3U, fp);
    }
    free(row);
    fclose(fp);
    return 0;
}

static int
load_boot_guard_file(const char *path, dagu_boot_guard_t *bg)
{
    if (!path || !bg) return -1;
    FILE *fp = fopen(path, "rb");
    if (!fp) return -2;
    size_t n = fread(bg, 1, sizeof(*bg), fp);
    fclose(fp);
    return (n == sizeof(*bg) && dagu_bg_validate(bg) == 0) ? 0 : -3;
}

static int
save_boot_guard_file(const char *path, const dagu_boot_guard_t *bg)
{
    if (!path || !bg || dagu_bg_validate(bg) != 0) return -1;
    char tmp[512];
    int tn = snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    if (tn < 0 || (size_t)tn >= sizeof(tmp)) return -2;
    FILE *fp = fopen(tmp, "wb");
    if (!fp) return -3;
    int ok = (fwrite(bg, 1, sizeof(*bg), fp) == sizeof(*bg) && fflush(fp) == 0);
#if defined(__linux__)
    if (ok && fsync(fileno(fp)) != 0) ok = 0;
#endif
    if (fclose(fp) != 0) ok = 0;
    if (!ok || rename(tmp, path) != 0) {
        remove(tmp);
        return -4;
    }
    return 0;
}

/* Load up to 6 sanitized ASCII tail lines from pstore/ramoops file into UI state */
static uint32_t
load_log_tail_file(const char *path, dagu_rec_state_t *st)
{
    if (!path || !st) return 0U;
    FILE *fp = fopen(path, "rb");
    if (!fp) return 0U;
    char ring[6][96];
    memset(ring, 0, sizeof(ring));
    uint32_t total = 0U;
    char line[256];
    while (fgets(line, sizeof(line), fp) != NULL) {
        size_t o = 0U;
        char clean[96];
        for (size_t i = 0; line[i] != '\0' && o + 1U < sizeof(clean); i++) {
            unsigned char ch = (unsigned char)line[i];
            if (ch == '\r' || ch == '\n') break;
            clean[o++] = (ch >= 0x20U && ch <= 0x7EU) ? (char)ch : ' ';
        }
        clean[o] = '\0';
        if (o == 0U) continue;
        memcpy(ring[total % 6U], clean, sizeof(clean));
        total++;
    }
    fclose(fp);
    if (total == 0U) return 0U;

    uint32_t count = (total < 6U) ? total : 6U;
    uint32_t start = (total > 6U) ? (total - 6U) : 0U;
    for (uint32_t i = 0; i < count; i++) {
        memcpy(st->log_lines[i], ring[(start + i) % 6U], sizeof(st->log_lines[i]));
    }
    st->log_count = count;
    return count;
}

static int
run_self_test(const char *home_ppm, const char *storage_ppm)
{
    /* 1. OEM Partition Guard hard firewall checks */
    static const char *const kMustBlock[] = {
        "xbl", "xbl_a", "xbl_b", "XBL_CONFIG_A", "abl_a", "tz", "hyp", "persist",
        "modem_a", "fsg", "fsc", "modemst1", "modemst2", "efs", "super",
        "vbmeta_system_a", "vbmeta_vendor_b", "metadata", "boot_a", "recovery",
        "ddr", "cdt", "cmnlib64_a", "storsec", "spunvm", "logfs", ""
    };
    for (size_t i = 0; i < sizeof(kMustBlock) / sizeof(kMustBlock[0]); i++) {
        ASSERT_TRUE(dagu_part_is_protected(kMustBlock[i]) == 1, "OEM partition must be protected");
        ASSERT_TRUE(dagu_part_validate_write(kMustBlock[i], 0x500000ULL, DAGU_USERDATA_FIRST_LBA, 0x3B00000ULL) == DAGU_PART_ERR_PROTECTED,
                    "Write to OEM protected partition must be refused");
    }

    /* 2. Unmeasured geometry (last_lba == 0) MUST refuse all partition writes & planning */
    dagu_macos_disk_plan_t plan;
    ASSERT_TRUE(dagu_part_validate_write("macos", 0x300000ULL, DAGU_USERDATA_FIRST_LBA, 0ULL) == DAGU_PART_ERR_UNMEASURED,
                "Unmeasured last_lba=0 refuses partition write");
    ASSERT_TRUE(dagu_part_plan_macos(DAGU_USERDATA_FIRST_LBA, 0ULL, 4096ULL, 64ULL, &plan) == DAGU_PART_ERR_UNMEASURED,
                "Unmeasured last_lba=0 refuses partition planning");

    /* 3. Measured 256 GB SKU simulation (userdata 0x290000..0x3B00000 -> ~224 GiB) */
    const uint64_t sim_last_lba = 0x3B00000ULL;
    ASSERT_TRUE(dagu_part_plan_macos(DAGU_USERDATA_FIRST_LBA, sim_last_lba, 4096ULL, 64ULL, &plan) == DAGU_PART_OK,
                "Safe macOS partition plan succeeded on measured 256 GB geometry");
    ASSERT_TRUE(plan.android_userdata.first_lba == DAGU_USERDATA_FIRST_LBA &&
                plan.android_userdata.last_lba + 1ULL == plan.macos_esp.first_lba &&
                plan.macos_esp.last_lba + 1ULL == plan.macos_nvram.first_lba &&
                plan.macos_nvram.last_lba + 1ULL == plan.macos_apfs.first_lba &&
                plan.macos_apfs.last_lba <= sim_last_lba &&
                (plan.macos_esp.first_lba % DAGU_ALIGN_LBAS) == 0ULL &&
                (plan.macos_apfs.first_lba % DAGU_ALIGN_LBAS) == 0ULL &&
                plan.android_userdata.size_mib >= 16U * 1024U &&
                plan.macos_apfs.size_mib == 64U * 1024U,
                "Non-overlapping 8 MiB aligned partition plan verified");
    ASSERT_TRUE(dagu_part_validate_write("macos", 0x1000ULL, DAGU_USERDATA_FIRST_LBA, sim_last_lba) == DAGU_PART_ERR_PROTECTED,
                "Out-of-bounds LBA below userdata refused");
    ASSERT_TRUE(dagu_part_validate_write_range("macos", plan.macos_apfs.first_lba, sim_last_lba + 1ULL, DAGU_USERDATA_FIRST_LBA, sim_last_lba) == DAGU_PART_ERR_PROTECTED,
                "Write range overrunning past userdata_last_lba into backup GPT refused");
    dagu_macos_disk_plan_t bad_plan;
    ASSERT_TRUE(dagu_part_plan_macos(DAGU_USERDATA_FIRST_LBA, UINT64_MAX, 4096ULL, 64ULL, &bad_plan) == DAGU_PART_ERR_BAD_GEOMETRY,
                "UINT64_MAX overflow last_lba refused");
    ASSERT_TRUE(dagu_part_validate_write_range("macos", plan.macos_apfs.first_lba, plan.macos_apfs.last_lba, DAGU_USERDATA_FIRST_LBA, sim_last_lba) == DAGU_PART_OK,
                "In-bounds macos slice range accepted");

    /* 4. Full Touch Recovery UI rendering, Boot Guard persistence, pstore reader & navigation */
    uint32_t *fb_buf = (uint32_t *)calloc((size_t)DAGU_BM_LOGICAL_W * DAGU_BM_LOGICAL_H, sizeof(uint32_t));
    ASSERT_TRUE(fb_buf != NULL, "Allocated recovery framebuffer");
    dagu_bm_fb_t fb = { fb_buf, DAGU_BM_LOGICAL_W, DAGU_BM_LOGICAL_H, DAGU_BM_LOGICAL_W, 0U };

    dagu_boot_guard_t bg;
    dagu_bg_init(&bg);
    bg.slot_a_rev = 1U; bg.slot_b_rev = 2U;
    dagu_bg_seal(&bg);

    dagu_rec_state_t st;
    dagu_rec_init(&st, &bg, sim_last_lba, 1U, 11U);
    dagu_rec_render(&fb, &st);
    if (home_ppm) ASSERT_TRUE(write_ppm(home_ppm, fb_buf, DAGU_BM_LOGICAL_W, DAGU_BM_LOGICAL_H) == 0, "Wrote recovery home PPM");

    /* Verify atomic boot-guard.bin save/load round-trip and pstore tail reader */
#if defined(__linux__)
    char bg_tmpl[] = "/tmp/dagu_rec_bg_XXXXXX";
    int bfd = mkstemp(bg_tmpl);
    ASSERT_TRUE(bfd >= 0, "Created temp boot-guard file");
    close(bfd);
    ASSERT_TRUE(save_boot_guard_file(bg_tmpl, &bg) == 0, "Saved boot-guard.bin atomically");
    dagu_boot_guard_t bg_reloaded;
    ASSERT_TRUE(load_boot_guard_file(bg_tmpl, &bg_reloaded) == 0 &&
                bg_reloaded.slot_b_rev == 2U && bg_reloaded.crc32 == bg.crc32,
                "Reloaded boot-guard.bin matches CRC32");
    remove(bg_tmpl);

    char log_tmpl[] = "/tmp/dagu_rec_pstore_XXXXXX";
    int lfd = mkstemp(log_tmpl);
    ASSERT_TRUE(lfd >= 0, "Created temp pstore file");
    close(lfd);
    FILE *lfp = fopen(log_tmpl, "wb");
    ASSERT_TRUE(lfp != NULL, "Opened temp pstore file");
    fprintf(lfp, "line1\nline2\nline3\nline4\nline5\nline6\n[PANIC] test tail line\n");
    fclose(lfp);
    ASSERT_TRUE(load_log_tail_file(log_tmpl, &st) == 6U &&
                strcmp(st.log_lines[5], "[PANIC] test tail line") == 0,
                "pstore tail reader captured newest 6 lines");
    remove(log_tmpl);
#endif

    /* Tap Tile 2 (Storage Guard) -> render Storage Guard screen */
    ASSERT_TRUE(dagu_rec_handle_touch(&st, st.tiles[2].x + 100U, st.tiles[2].y + 100U) == DAGU_REC_CMD_NONE &&
                st.screen == DAGU_REC_SCREEN_STORAGE, "Tile 2 opened Storage Guard screen");
    dagu_rec_render(&fb, &st);
    if (storage_ppm) ASSERT_TRUE(write_ppm(storage_ppm, fb_buf, DAGU_BM_LOGICAL_W, DAGU_BM_LOGICAL_H) == 0, "Wrote storage guard PPM");

    /* Tap Back -> Home -> Tile 1 (Boot Slots) -> Manual Rollback (A -> B) */
    ASSERT_TRUE(dagu_rec_handle_touch(&st, st.back_btn.x + 50U, st.back_btn.y + 50U) == DAGU_REC_CMD_NONE &&
                st.screen == DAGU_REC_SCREEN_HOME, "Back returned to Home");
    ASSERT_TRUE(dagu_rec_handle_touch(&st, st.tiles[1].x + 100U, st.tiles[1].y + 100U) == DAGU_REC_CMD_NONE &&
                st.screen == DAGU_REC_SCREEN_SLOTS, "Tile 1 opened Boot Slots screen");
    ASSERT_TRUE(dagu_rec_handle_touch(&st, st.action1_btn.x + 50U, st.action1_btn.y + 50U) == DAGU_REC_CMD_ROLLBACK_SLOT &&
                st.guard.active_slot == DAGU_BG_SLOT_B && dagu_bg_validate(&st.guard) == 0,
                "1-tap Manual Rollback switched Slot A -> Slot B & sealed CRC32");
    dagu_rec_render(&fb, &st);

    /* Tap Back -> Tile 0 (Update) -> Verify & Stage (must stay 0% until apply_live_update succeeds) */
    (void)dagu_rec_handle_touch(&st, st.back_btn.x + 50U, st.back_btn.y + 50U);
    (void)dagu_rec_handle_touch(&st, st.tiles[0].x + 100U, st.tiles[0].y + 100U);
    ASSERT_TRUE(dagu_rec_handle_touch(&st, st.action1_btn.x + 50U, st.action1_btn.y + 50U) == DAGU_REC_CMD_APPLY_UPDATE &&
                st.update_pct == 0U, "Update screen requests live apply without faking 100%");
    dagu_rec_render(&fb, &st);

    /* Visit Firmware & Logs screens + Reboot tile */
    (void)dagu_rec_handle_touch(&st, st.back_btn.x + 50U, st.back_btn.y + 50U);
    (void)dagu_rec_handle_touch(&st, st.tiles[3].x + 100U, st.tiles[3].y + 100U);
    dagu_rec_render(&fb, &st);
    (void)dagu_rec_handle_touch(&st, st.back_btn.x + 50U, st.back_btn.y + 50U);
    (void)dagu_rec_handle_touch(&st, st.tiles[4].x + 100U, st.tiles[4].y + 100U);
    dagu_rec_render(&fb, &st);
    (void)dagu_rec_handle_touch(&st, st.back_btn.x + 50U, st.back_btn.y + 50U);
    ASSERT_TRUE(dagu_rec_handle_touch(&st, st.tiles[5].x + 100U, st.tiles[5].y + 100U) == DAGU_REC_CMD_REBOOT_MACOS,
                "Tile 5 triggered Reboot to Boot Menu");

    free(fb_buf);
    printf("PASS: dagu-recovery-ui self-test (OEM firewall + range/overflow + boot-guard/pstore + 6 screens + rollback OK)\n");
    return 0;
}

#if defined(__linux__)
static int
read_u64_sysfs(const char *path, uint64_t *out)
{
    FILE *fp = fopen(path, "r");
    if (!fp) return -1;
    unsigned long long v = 0ULL;
    int ok = (fscanf(fp, "%llu", &v) == 1);
    fclose(fp);
    if (!ok) return -2;
    *out = (uint64_t)v;
    return 0;
}

/* Probe real measured userdata last_lba from Linux sysfs (returns 0ULL if unavailable -> safety locked) */
static uint64_t
probe_live_userdata_last_lba(void)
{
    static const char *const kLinks[] = {
        "/dev/block/by-name/userdata",
        "/dev/disk/by-partlabel/userdata",
        "/dev/sda34",
    };
    char resolved[PATH_MAX];
    const char *part = NULL;
    for (size_t i = 0; i < sizeof(kLinks) / sizeof(kLinks[0]); i++) {
        if (realpath(kLinks[i], resolved) != NULL) {
            const char *slash = strrchr(resolved, '/');
            part = slash ? (slash + 1) : resolved;
            break;
        }
    }
    if (!part || !part[0]) return 0ULL;

    char disk[64];
    size_t di = 0;
    while (part[di] && !(part[di] >= '0' && part[di] <= '9') && di + 1U < sizeof(disk)) {
        disk[di] = part[di];
        di++;
    }
    disk[di] = '\0';
    if (!disk[0]) return 0ULL;

    char p_start[256], p_size[256], p_lbs[256];
    snprintf(p_start, sizeof(p_start), "/sys/block/%.63s/%.63s/start", disk, part);
    snprintf(p_size,  sizeof(p_size),  "/sys/block/%.63s/%.63s/size",  disk, part);
    snprintf(p_lbs,   sizeof(p_lbs),   "/sys/block/%.63s/queue/logical_block_size", disk);

    uint64_t start512 = 0, size512 = 0, lbs = 4096ULL;
    if (read_u64_sysfs(p_start, &start512) != 0 || read_u64_sysfs(p_size, &size512) != 0) return 0ULL;
    (void)read_u64_sysfs(p_lbs, &lbs);
    if (lbs != DAGU_UFS_LBA_BYTES) return 0ULL;
    uint64_t scale = lbs / 512ULL;
    if ((start512 % scale) != 0ULL || (size512 % scale) != 0ULL || size512 == 0ULL) return 0ULL;
    uint64_t first_lba = start512 / scale;
    uint64_t count_lba = size512 / scale;
    if (first_lba != DAGU_USERDATA_FIRST_LBA) return 0ULL;
    return first_lba + count_lba - 1ULL;
}

static uint32_t
probe_live_firmware_ready(const char *esp_dir)
{
    static const char *const kBlobs[11] = {
        "dagu-bt-firmware.bin", "a650_gmu.bin", "a650_sqe.fw",
        "a650_zap.mdt", "a650_zap.b00", "a650_zap.b01", "a650_zap.b02",
        "amss.bin", "m3.bin", "board-2.bin", "adsp.mdt"
    };
    uint32_t ready = 0U;
    for (size_t i = 0; i < 11U; i++) {
        char p1[512], p2[512];
        snprintf(p1, sizeof(p1), "%s/EFI/DAGU/firmware/%s", esp_dir, kBlobs[i]);
        snprintf(p2, sizeof(p2), "/Library/Firmware/dagu/%s", kBlobs[i]);
        if (access(p1, R_OK) == 0 || access(p2, R_OK) == 0) ready++;
    }
    return ready;
}

static int
find_first_daguupd(const char *dir_path, char *out_path, size_t cap)
{
    DIR *d = opendir(dir_path);
    if (!d) return -1;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        size_t nlen = strlen(de->d_name);
        if (nlen > 8U && strcmp(de->d_name + nlen - 8U, ".daguupd") == 0) {
            int n = snprintf(out_path, cap, "%s/%s", dir_path, de->d_name);
            closedir(d);
            return (n > 0 && (size_t)n < cap) ? 0 : -2;
        }
    }
    closedir(d);
    return -1;
}

/* Execute dagu-updater.py via fork()+execv() with zero shell expansion */
static int
apply_live_update(const char *esp_dir, dagu_rec_state_t *st)
{
    char bundle[512] = "";
    char esp_upd_dir[512];
    snprintf(esp_upd_dir, sizeof(esp_upd_dir), "%s/EFI/DAGU/updates", esp_dir);
    if (find_first_daguupd("/tmp/updates", bundle, sizeof(bundle)) != 0 &&
        find_first_daguupd(esp_upd_dir, bundle, sizeof(bundle)) != 0) {
        st->update_pct = 0U;
        snprintf(st->status_banner, sizeof(st->status_banner),
                 "NO .DAGUUPD FOUND IN /TMP/UPDATES OR ESP/EFI/DAGU/UPDATES");
        return -1;
    }

    const char *updater = (access("/bin/dagu-updater.py", R_OK) == 0) ? "/bin/dagu-updater.py" : "scripts/dagu-updater/dagu-updater.py";
    char pubkey[512];
    snprintf(pubkey, sizeof(pubkey), "%s/EFI/DAGU/update-pub.pem", esp_dir);
    if (access(pubkey, R_OK) != 0) {
        st->update_pct = 0U;
        snprintf(st->status_banner, sizeof(st->status_banner),
                 "REFUSED: MISSING ED25519 PUBKEY (EFI/DAGU/update-pub.pem)");
        return -4;
    }

    pid_t pid = fork();
    if (pid < 0) {
        st->update_pct = 0U;
        snprintf(st->status_banner, sizeof(st->status_banner), "UPDATE FAILED: FORK ERROR");
        return -2;
    }
    if (pid == 0) {
        char *argv[] = {
            (char *)"/usr/bin/python3", (char *)updater, (char *)"apply",
            bundle, (char *)"--esp-dir", (char *)esp_dir,
            (char *)"--pubkey", pubkey, NULL
        };
        execv(argv[0], argv);
        _exit(127);
    }
    int wstatus = 0;
    pid_t w;
    do {
        w = waitpid(pid, &wstatus, 0);
    } while (w < 0 && errno == EINTR);
    if (w < 0 || !WIFEXITED(wstatus) || WEXITSTATUS(wstatus) != 0) {
        st->update_pct = 0U;
        snprintf(st->status_banner, sizeof(st->status_banner),
                 "UPDATE VERIFICATION OR STAGING FAILED (CHECK SHA256 / ED25519 SIG)");
        return -3;
    }
    st->update_pct = 100U;
    snprintf(st->status_banner, sizeof(st->status_banner), "UPDATE VERIFIED & STAGED TO INACTIVE SLOT");
    return 0;
}

static uint32_t
scale_evdev_axis(int32_t val, int32_t amin, int32_t amax, uint32_t target_max)
{
    if (amax <= amin) {
        if (val < 0) return 0U;
        return ((uint32_t)val > target_max) ? target_max : (uint32_t)val;
    }
    if (val <= amin) return 0U;
    if (val >= amax) return target_max;
    uint64_t num = (uint64_t)((int64_t)val - (int64_t)amin) * (uint64_t)target_max;
    uint64_t den = (uint64_t)((int64_t)amax - (int64_t)amin);
    return (uint32_t)(num / den);
}

static int
run_linux_fb(const char *fb_dev, const char *touch_dev, const char *esp_dir)
{
    int fbfd = open(fb_dev, O_RDWR);
    if (fbfd < 0) { perror(fb_dev); return 1; }
    struct fb_var_screeninfo vinfo;
    struct fb_fix_screeninfo finfo;
    if (ioctl(fbfd, FBIOGET_VSCREENINFO, &vinfo) != 0 || ioctl(fbfd, FBIOGET_FSCREENINFO, &finfo) != 0) {
        perror("fbdev ioctl"); close(fbfd); return 1;
    }
    if (vinfo.bits_per_pixel != 32U || vinfo.xres == 0U || vinfo.yres == 0U ||
        (size_t)finfo.smem_len < (size_t)vinfo.yres * (size_t)finfo.line_length) {
        fprintf(stderr, "dagu-recovery: unsupported framebuffer geometry (%ux%u @ %ubpp, smem=%u)\n",
                vinfo.xres, vinfo.yres, vinfo.bits_per_pixel, finfo.smem_len);
        close(fbfd);
        return 1;
    }
    size_t map_sz = (size_t)finfo.smem_len;
    void *mem = mmap(NULL, map_sz, PROT_READ | PROT_WRITE, MAP_SHARED, fbfd, 0);
    if (mem == MAP_FAILED) { perror("mmap fb0"); close(fbfd); return 1; }

    dagu_bm_fb_t fb = {
        (uint32_t *)mem, vinfo.xres, vinfo.yres, finfo.line_length / 4U,
        (vinfo.yres > vinfo.xres) ? 1U : 0U
    };

    char guard_file[512];
    snprintf(guard_file, sizeof(guard_file), "%s/EFI/DAGU/boot-guard.bin", esp_dir);
    dagu_boot_guard_t bg;
    if (load_boot_guard_file(guard_file, &bg) != 0) {
        dagu_bg_init(&bg);
    }

    uint64_t live_last_lba = probe_live_userdata_last_lba();
    uint32_t live_fw_ready = probe_live_firmware_ready(esp_dir);
    dagu_rec_state_t st;
    dagu_rec_init(&st, &bg, live_last_lba, live_fw_ready, 11U);
    if (access("/sys/class/net/usb0", F_OK) == 0) {
        snprintf(st.status_banner, sizeof(st.status_banner),
                 "USB0 INTERFACE DETECTED | OEM PARTITIONS LOCKED");
    }
    if (load_log_tail_file("/sys/fs/pstore/console-ramoops-0", &st) == 0U &&
        load_log_tail_file("/sys/fs/pstore/dmesg-ramoops-0", &st) == 0U) {
        snprintf(st.log_lines[3], sizeof(st.log_lines[3]),
                 (access("/sys/fs/pstore", R_OK) == 0) ? "[PSTORE] MOUNTED: NO RAMOOPS PANIC FILE"
                                                       : "[PSTORE] UNAVAILABLE (/SYS/FS/PSTORE NOT MOUNTED)");
    }
    dagu_rec_render(&fb, &st);

    dagu_rec_cmd_t final_cmd = DAGU_REC_CMD_NONE;
    int tfd = touch_dev ? open(touch_dev, O_RDONLY) : -1;
    if (tfd < 0) {
        fprintf(stderr, "dagu-recovery: touchscreen input unavailable (%s)\n", touch_dev ? touch_dev : "none");
        munmap(mem, map_sz);
        close(fbfd);
        return 1;
    }
    {
        struct input_absinfo abs_x = { 0 }, abs_y = { 0 };
        if (ioctl(tfd, EVIOCGABS(ABS_MT_POSITION_X), &abs_x) != 0) (void)ioctl(tfd, EVIOCGABS(ABS_X), &abs_x);
        if (ioctl(tfd, EVIOCGABS(ABS_MT_POSITION_Y), &abs_y) != 0) (void)ioctl(tfd, EVIOCGABS(ABS_Y), &abs_y);

        struct input_event ev;
        int32_t raw_x = 0, raw_y = 0;
        int lift_pending = 0;
        while (read(tfd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
            if (ev.type == EV_ABS && (ev.code == ABS_MT_POSITION_X || ev.code == ABS_X)) raw_x = ev.value;
            if (ev.type == EV_ABS && (ev.code == ABS_MT_POSITION_Y || ev.code == ABS_Y)) raw_y = ev.value;
            if ((ev.type == EV_ABS && ev.code == ABS_MT_TRACKING_ID && ev.value == -1) ||
                (ev.type == EV_KEY && ev.code == BTN_TOUCH && ev.value == 0)) {
                lift_pending = 1;
            }
            if (ev.type == EV_SYN && ev.code == SYN_REPORT && lift_pending) {
                lift_pending = 0;
                uint32_t px = scale_evdev_axis(raw_x, abs_x.minimum, abs_x.maximum, fb.width  - 1U);
                uint32_t py = scale_evdev_axis(raw_y, abs_y.minimum, abs_y.maximum, fb.height - 1U);
                uint32_t lx = fb.rotate_cw90 ? py : px;
                uint32_t ly = fb.rotate_cw90 ? (fb.width - 1U - px) : py;
                if (lx >= DAGU_BM_LOGICAL_W) lx = DAGU_BM_LOGICAL_W - 1U;
                if (ly >= DAGU_BM_LOGICAL_H) ly = DAGU_BM_LOGICAL_H - 1U;

                dagu_boot_guard_t prev_guard = st.guard;
                dagu_rec_cmd_t cmd = dagu_rec_handle_touch(&st, lx, ly);
                if (cmd == DAGU_REC_CMD_ROLLBACK_SLOT || cmd == DAGU_REC_CMD_MARK_HEALTHY) {
                    if (save_boot_guard_file(guard_file, &st.guard) != 0) {
                        st.guard = prev_guard; /* Revert in-memory state if disk write failed */
                        snprintf(st.status_banner, sizeof(st.status_banner),
                                 "ERROR: FAILED WRITING %.90s", guard_file);
                    }
                    st.dirty = 1U;
                } else if (cmd == DAGU_REC_CMD_APPLY_UPDATE) {
                    if (apply_live_update(esp_dir, &st) == 0) {
                        (void)load_boot_guard_file(guard_file, &st.guard);
                    }
                    st.dirty = 1U;
                }
                if (st.dirty) dagu_rec_render(&fb, &st);
                if (cmd == DAGU_REC_CMD_REBOOT_MACOS || cmd == DAGU_REC_CMD_REBOOT_FASTBOOT) {
                    final_cmd = cmd;
                    break;
                }
            }
        }
        close(tfd);
    }

    munmap(mem, map_sz);
    close(fbfd);

    if (final_cmd == DAGU_REC_CMD_REBOOT_FASTBOOT) {
        sync();
        (void)syscall(SYS_reboot, LINUX_REBOOT_MAGIC1, LINUX_REBOOT_MAGIC2,
                      LINUX_REBOOT_CMD_RESTART2, "bootloader");
    } else if (final_cmd == DAGU_REC_CMD_REBOOT_MACOS) {
        sync();
        (void)reboot(RB_AUTOBOOT);
    }
    return 0;
}
#endif

int
main(int argc, char **argv)
{
    int self_test = 0;
    const char *home_ppm = NULL, *storage_ppm = NULL;
    const char *fb_dev = NULL, *touch_dev = NULL;
    const char *esp_dir = "/mnt/esp";

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--self-test") == 0) self_test = 1;
        else if (strcmp(argv[i], "--home-ppm") == 0 && i + 1 < argc) home_ppm = argv[++i];
        else if (strcmp(argv[i], "--storage-ppm") == 0 && i + 1 < argc) storage_ppm = argv[++i];
        else if (strcmp(argv[i], "--fb") == 0 && i + 1 < argc) fb_dev = argv[++i];
        else if (strcmp(argv[i], "--touch") == 0 && i + 1 < argc) touch_dev = argv[++i];
        else if (strcmp(argv[i], "--esp") == 0 && i + 1 < argc) esp_dir = argv[++i];
    }

    if (self_test || !fb_dev) {
        return run_self_test(home_ppm, storage_ppm);
    }
#if defined(__linux__)
    return run_linux_fb(fb_dev, touch_dev, esp_dir);
#else
    (void)touch_dev; (void)esp_dir;
    return run_self_test(home_ppm, storage_ppm);
#endif
}

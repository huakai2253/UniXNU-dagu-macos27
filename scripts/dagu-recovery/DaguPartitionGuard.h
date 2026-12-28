// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure-C Hardware Partition Safety Firewall & Safe Userdata Slicer
 * for Xiaomi Pad 5 Pro 12.4 (dagu / 22081281AC, SM8250-AC, UFS 3.1 4096B LBA).
 *
 * Non-negotiable safety invariants:
 *   1. Immutable OEM protected denylist (xbl, abl, tz, hyp, persist, modem, fsg, efs,
 *      modemst1/2, super, vbmeta*, metadata, boot*, recovery, etc.) can NEVER be written,
 *      resized, or deleted by any recovery/installer action.
 *   2. Refuses any partition mutation if `userdata_last_lba == 0` (must be measured on the
 *      exact target 128/256/512 GB tablet via `sgdisk -p /dev/block/sda`).
 *   3. Carves macOS ESP (256 MiB) + NVRAM (8 MiB) + macOS APFS (>= 64 GiB) strictly inside
 *      the 8 MiB-aligned tail of `userdata` (first_lba = 0x290000) while preserving >= 16 GiB
 *      for stock HyperOS Android.
 */
#ifndef DAGU_PARTITION_GUARD_H
#define DAGU_PARTITION_GUARD_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DAGU_UFS_LBA_BYTES            4096ULL
#define DAGU_USERDATA_FIRST_LBA       0x290000ULL /* Measured from dagu rawprogram0.xml (sda34) */
#define DAGU_ALIGN_LBAS               2048ULL     /* 8 MiB / 4096 B */
#define DAGU_MIN_ANDROID_GIB          16ULL
#define DAGU_MIN_MACOS_GIB            64ULL
#define DAGU_MACOS_ESP_MIB            256ULL
#define DAGU_MACOS_NVRAM_MIB          8ULL

#define DAGU_PART_OK                  0
#define DAGU_PART_ERR_ARG             (-1)
#define DAGU_PART_ERR_PROTECTED       (-2)
#define DAGU_PART_ERR_UNMEASURED      (-3)
#define DAGU_PART_ERR_BAD_GEOMETRY    (-4)
#define DAGU_PART_ERR_TOO_SMALL       (-5)

typedef struct dagu_part_slice {
    char     name[24];
    uint64_t first_lba;
    uint64_t last_lba;
    uint64_t size_mib;
} dagu_part_slice_t;

typedef struct dagu_macos_disk_plan {
    dagu_part_slice_t android_userdata;
    dagu_part_slice_t macos_esp;
    dagu_part_slice_t macos_nvram;
    dagu_part_slice_t macos_apfs;
    uint64_t          total_userdata_gib;
} dagu_macos_disk_plan_t;

static inline char
dagu_ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static inline int
dagu_streq_nocase(const char *a, const char *b)
{
    if (!a || !b) return 0;
    while (*a && *b) {
        if (dagu_ascii_lower(*a) != dagu_ascii_lower(*b)) return 0;
        a++; b++;
    }
    return (*a == '\0' && *b == '\0') ? 1 : 0;
}

static inline int
dagu_strprefix_nocase(const char *s, const char *prefix)
{
    if (!s || !prefix) return 0;
    while (*prefix) {
        if (dagu_ascii_lower(*s) != dagu_ascii_lower(*prefix)) return 0;
        s++; prefix++;
    }
    return 1;
}

/* Returns 1 if the GPT partition name is an immutable OEM/boot/radio/calibration partition */
static inline int
dagu_part_is_protected(const char *part_name)
{
    if (!part_name || !part_name[0]) return 1; /* Blank/unknown names are protected by default */
    static const char *const kExactProtected[] = {
        "xbl", "xbl_a", "xbl_b", "xbl_config", "xbl_config_a", "xbl_config_b",
        "abl", "abl_a", "abl_b", "tz", "tz_a", "tz_b", "hyp", "hyp_a", "hyp_b",
        "devcfg", "devcfg_a", "devcfg_b", "keymaster", "keymaster_a", "keymaster_b",
        "aop", "aop_a", "aop_b", "qupfw", "qupfw_a", "qupfw_b", "uefisecapp",
        "persist", "persistbak", "modem", "modem_a", "modem_b", "fsg", "fsc",
        "modemst1", "modemst2", "efs", "ssd", "misc", "keystore", "frp",
        "metadata", "super", "boot", "boot_a", "boot_b", "dtbo", "dtbo_a", "dtbo_b",
        "vendor_boot", "vendor_boot_a", "vendor_boot_b", "recovery", "recovery_a", "recovery_b",
        "rawdump", "cust", "splash", "logo", "bluetooth", "bluetooth_a", "bluetooth_b",
        "dsp", "dsp_a", "dsp_b",
        "ddr", "cdt", "cmnlib", "cmnlib_a", "cmnlib_b", "cmnlib64", "cmnlib64_a", "cmnlib64_b",
        "featenabler", "featenabler_a", "featenabler_b", "imagefv", "imagefv_a", "imagefv_b",
        "multiimgoem", "multiimgoem_a", "multiimgoem_b", "storsec", "spunvm", "secdata",
        "limits", "logfs", "apdp", "msadp", "dip", "toolsfv",
    };
    const size_t n = sizeof(kExactProtected) / sizeof(kExactProtected[0]);
    for (size_t i = 0; i < n; i++) {
        if (dagu_streq_nocase(part_name, kExactProtected[i])) return 1;
    }
    if (dagu_strprefix_nocase(part_name, "vbmeta")) return 1;
    if (dagu_strprefix_nocase(part_name, "xbl"))    return 1;
    if (dagu_strprefix_nocase(part_name, "abl"))    return 1;
    return 0;
}

/* Validate whether a partition write range [target_first_lba, target_last_lba] is permitted */
static inline int
dagu_part_validate_write_range(const char *part_name, uint64_t target_first_lba, uint64_t target_last_lba,
                               uint64_t userdata_first_lba, uint64_t userdata_last_lba)
{
    if (dagu_part_is_protected(part_name)) return DAGU_PART_ERR_PROTECTED;
    if (userdata_last_lba == 0ULL) return DAGU_PART_ERR_UNMEASURED;
    if (userdata_first_lba != DAGU_USERDATA_FIRST_LBA || userdata_last_lba <= userdata_first_lba) {
        return DAGU_PART_ERR_BAD_GEOMETRY;
    }
    if (target_last_lba < target_first_lba) {
        return DAGU_PART_ERR_BAD_GEOMETRY;
    }
    if (target_first_lba < userdata_first_lba || target_last_lba > userdata_last_lba) {
        return DAGU_PART_ERR_PROTECTED;
    }
    return DAGU_PART_OK;
}

/* Validate whether a single LBA / partition start target is permitted to be modified */
static inline int
dagu_part_validate_write(const char *part_name, uint64_t target_first_lba,
                         uint64_t userdata_first_lba, uint64_t userdata_last_lba)
{
    return dagu_part_validate_write_range(part_name, target_first_lba, target_first_lba,
                                          userdata_first_lba, userdata_last_lba);
}

static inline uint64_t
dagu_align_up_u64(uint64_t v, uint64_t a)
{
    return ((v + a - 1ULL) / a) * a;
}

static inline uint64_t
dagu_align_down_u64(uint64_t v, uint64_t a)
{
    return (v / a) * a;
}

/* Compute an 8 MiB-aligned, non-overlapping macOS partition plan strictly inside measured `userdata` */
static inline int
dagu_part_plan_macos(uint64_t userdata_first_lba, uint64_t userdata_last_lba,
                     uint64_t lba_bytes, uint64_t desired_macos_gib,
                     dagu_macos_disk_plan_t *out)
{
    if (!out) return DAGU_PART_ERR_ARG;
    memset(out, 0, sizeof(*out));
    if (lba_bytes != DAGU_UFS_LBA_BYTES || userdata_first_lba != DAGU_USERDATA_FIRST_LBA) {
        return DAGU_PART_ERR_BAD_GEOMETRY;
    }
    if (userdata_last_lba == 0ULL) return DAGU_PART_ERR_UNMEASURED;
    if (userdata_last_lba <= userdata_first_lba || userdata_last_lba >= (UINT64_MAX / lba_bytes) - 1ULL) {
        return DAGU_PART_ERR_BAD_GEOMETRY;
    }
    if (desired_macos_gib > 4096ULL) {
        return DAGU_PART_ERR_TOO_SMALL;
    }

    uint64_t total_lbas = (userdata_last_lba - userdata_first_lba) + 1ULL;
    uint64_t total_mib  = (total_lbas * lba_bytes) / (1024ULL * 1024ULL);
    uint64_t mac_gib    = (desired_macos_gib >= DAGU_MIN_MACOS_GIB) ? desired_macos_gib : DAGU_MIN_MACOS_GIB;
    uint64_t min_needed_mib = (DAGU_MIN_ANDROID_GIB * 1024ULL) + DAGU_MACOS_ESP_MIB +
                              DAGU_MACOS_NVRAM_MIB + (mac_gib * 1024ULL) + 64ULL;
    if (total_mib < min_needed_mib) return DAGU_PART_ERR_TOO_SMALL;

    uint64_t esp_lbas   = (DAGU_MACOS_ESP_MIB * 1024ULL * 1024ULL) / lba_bytes;
    uint64_t nvram_lbas = (DAGU_MACOS_NVRAM_MIB * 1024ULL * 1024ULL) / lba_bytes;
    uint64_t mac_lbas   = (mac_gib * 1024ULL * 1024ULL * 1024ULL) / lba_bytes;

    uint64_t usable_end = dagu_align_down_u64(userdata_last_lba + 1ULL, DAGU_ALIGN_LBAS);
    uint64_t mac_start  = usable_end - mac_lbas;
    uint64_t nv_start   = mac_start - nvram_lbas;
    uint64_t esp_start  = nv_start - esp_lbas;

    if (esp_start <= userdata_first_lba) return DAGU_PART_ERR_TOO_SMALL;
    uint64_t android_lbas = esp_start - userdata_first_lba;
    if ((android_lbas * lba_bytes) < (DAGU_MIN_ANDROID_GIB * 1024ULL * 1024ULL * 1024ULL)) {
        return DAGU_PART_ERR_TOO_SMALL;
    }

    memcpy(out->android_userdata.name, "userdata", 9U);
    out->android_userdata.first_lba = userdata_first_lba;
    out->android_userdata.last_lba  = esp_start - 1ULL;
    out->android_userdata.size_mib  = (android_lbas * lba_bytes) / (1024ULL * 1024ULL);

    memcpy(out->macos_esp.name, "macos_esp", 10U);
    out->macos_esp.first_lba = esp_start;
    out->macos_esp.last_lba  = nv_start - 1ULL;
    out->macos_esp.size_mib  = DAGU_MACOS_ESP_MIB;

    memcpy(out->macos_nvram.name, "macos_nvram", 12U);
    out->macos_nvram.first_lba = nv_start;
    out->macos_nvram.last_lba  = mac_start - 1ULL;
    out->macos_nvram.size_mib  = DAGU_MACOS_NVRAM_MIB;

    memcpy(out->macos_apfs.name, "macos", 6U);
    out->macos_apfs.first_lba = mac_start;
    out->macos_apfs.last_lba  = usable_end - 1ULL;
    out->macos_apfs.size_mib  = mac_gib * 1024ULL;

    out->total_userdata_gib = total_mib / 1024ULL;
    return DAGU_PART_OK;
}

#ifdef __cplusplus
}
#endif

#endif /* DAGU_PARTITION_GUARD_H */

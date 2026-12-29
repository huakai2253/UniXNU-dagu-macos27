// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure-C Qualcomm AOP Command Database (cmd-db) Parser for Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC).
 *
 * Physical base verified in bootimg/dagu.dtb:
 *   reserved-memory@80860000 { compatible = "qcom,cmd-db"; reg = <0x0 0x80860000 0x0 0x20000>; };
 *
 * Binary layout matches Linux drivers/soc/qcom/cmd-db.c:
 *   - Header (144 bytes): u32 version, u32 magic (0x0C0330DB), 8 x 16-byte slave descriptors
 *     (u16 slave_id, u16 header_offset, u16 data_offset, u16 cnt, u16 version, u16 reserved[3]),
 *     u32 checksum, u32 reserved.
 *   - Entries (24 bytes each at 144 + slave.header_offset):
 *     char id[8], u32 priority[2], u32 addr, u16 len, u16 offset (aux data at 144 + data_offset + offset).
 *
 * Supplies exact ARC voltage level tables (gfx.lvl, mx.lvl, cx.lvl) and BCM RPMh addresses
 * (MC0, SH0, ACV, CN0) directly to A650GmuBuildStartup() without hardcoded board guesses.
 * Zero XNU kernel dependencies: builds identically in XNU IOKit and host tests.
 */
#ifndef DAGU_CMD_DB_H
#define DAGU_CMD_DB_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "DaguBoardHardware.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DAGU_CMD_DB_MAGIC            0x0C0330DBU
#define DAGU_CMD_DB_HEADER_BYTES     144U
#define DAGU_CMD_DB_MAX_SLAVES       8U
#define DAGU_CMD_DB_SLAVE_BYTES      16U
#define DAGU_CMD_DB_ENTRY_BYTES      24U

typedef struct dagu_cmd_db_entry {
    uint32_t       addr;
    const uint8_t *aux_data;
    uint16_t       aux_len;
    uint16_t       slave_id;
} dagu_cmd_db_entry_t;

typedef struct dagu_a650_cmddb_resources {
    const uint8_t *gfx_lvl;
    size_t         gfx_bytes;
    const uint8_t *mx_lvl;
    size_t         mx_bytes;
    const uint8_t *cx_lvl;
    size_t         cx_bytes;
    uint32_t       mc0_addr;
    uint32_t       sh0_addr;
    uint32_t       acv_addr;
    uint32_t       cn0_addr;
} dagu_a650_cmddb_resources_t;

static inline uint8_t
dagu_cmddb_u8(const uint8_t *p)
{
    return *(const volatile uint8_t *)p;
}

static inline uint16_t
dagu_cmddb_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)dagu_cmddb_u8(p) | ((uint16_t)dagu_cmddb_u8(p + 1U) << 8));
}

static inline uint32_t
dagu_cmddb_u32(const uint8_t *p)
{
    return (uint32_t)dagu_cmddb_u8(p) |
           ((uint32_t)dagu_cmddb_u8(p + 1U) << 8) |
           ((uint32_t)dagu_cmddb_u8(p + 2U) << 16) |
           ((uint32_t)dagu_cmddb_u8(p + 3U) << 24);
}

/* Safe byte-wise compare on Device-nGnRnE MMIO memory (avoids unaligned/vector memcmp Alignment Fault) */
static inline int
dagu_cmddb_id_eq8(const uint8_t *mmio_id, const uint8_t wanted[8])
{
    for (size_t i = 0; i < 8U; i++) {
        if (dagu_cmddb_u8(mmio_id + i) != wanted[i]) return 0;
    }
    return 1;
}

/* Look up an RPMh resource by 1..8-char ASCII ID inside Qualcomm AOP cmd-db.
 * Returns 0 on success, -1 invalid/non-cmddb, -2 not found, -3 corrupt bounds. */
static inline int
dagu_cmd_db_find(const uint8_t *db, size_t bytes, const char *name, dagu_cmd_db_entry_t *out)
{
    if (!db || !name || !out || bytes < DAGU_CMD_DB_HEADER_BYTES) return -1;
    if (dagu_cmddb_u32(db + 4U) != DAGU_CMD_DB_MAGIC) return -1;

    uint8_t wanted[8];
    memset(wanted, 0, sizeof(wanted));
    for (size_t i = 0; i < 8U && name[i] != '\0'; i++) {
        wanted[i] = (uint8_t)name[i];
    }

    for (size_t s = 0; s < DAGU_CMD_DB_MAX_SLAVES; s++) {
        size_t soff = 8U + s * DAGU_CMD_DB_SLAVE_BYTES;
        uint16_t slave_id = dagu_cmddb_u16(db + soff + 0U);
        if (slave_id == 0U) continue;
        uint16_t hdr_off  = dagu_cmddb_u16(db + soff + 2U);
        uint16_t data_off = dagu_cmddb_u16(db + soff + 4U);
        uint16_t cnt      = dagu_cmddb_u16(db + soff + 6U);

        size_t heads = DAGU_CMD_DB_HEADER_BYTES + (size_t)hdr_off;
        if (heads > bytes || (size_t)cnt * DAGU_CMD_DB_ENTRY_BYTES > bytes - heads) return -3;

        for (size_t e = 0; e < cnt; e++) {
            size_t eoff = heads + e * DAGU_CMD_DB_ENTRY_BYTES;
            if (!dagu_cmddb_id_eq8(db + eoff, wanted)) continue;

            uint32_t addr    = dagu_cmddb_u32(db + eoff + 16U);
            uint16_t aux_len = dagu_cmddb_u16(db + eoff + 20U);
            uint16_t aux_off = dagu_cmddb_u16(db + eoff + 22U);
            if (addr == 0U) return -3;

            const uint8_t *aux_ptr = NULL;
            if (aux_len > 0U) {
                size_t aux_pos = DAGU_CMD_DB_HEADER_BYTES + (size_t)data_off + (size_t)aux_off;
                if (aux_pos > bytes || (size_t)aux_len > bytes - aux_pos) return -3;
                aux_ptr = db + aux_pos;
            }
            out->addr     = addr;
            out->aux_data = aux_ptr;
            out->aux_len  = aux_len;
            out->slave_id = slave_id;
            return 0;
        }
    }
    return -2;
}

/* Extract all 7 SM8250 Adreno 650 GMU HFI resources (gfx.lvl, mx.lvl, cx.lvl, MC0, SH0, ACV, CN0) */
static inline int
dagu_cmd_db_load_a650_resources(const uint8_t *db, size_t bytes, dagu_a650_cmddb_resources_t *out)
{
    if (!db || !out) return -1;
    memset(out, 0, sizeof(*out));
    dagu_cmd_db_entry_t e;

    if (dagu_cmd_db_find(db, bytes, "gfx.lvl", &e) != 0 || !e.aux_data || e.aux_len < 2U) return -2;
    out->gfx_lvl = e.aux_data; out->gfx_bytes = e.aux_len;
    if (dagu_cmd_db_find(db, bytes, "mx.lvl", &e) != 0 || !e.aux_data || e.aux_len < 2U) return -3;
    out->mx_lvl = e.aux_data; out->mx_bytes = e.aux_len;
    if (dagu_cmd_db_find(db, bytes, "cx.lvl", &e) != 0 || !e.aux_data || e.aux_len < 2U) return -4;
    out->cx_lvl = e.aux_data; out->cx_bytes = e.aux_len;

    if (dagu_cmd_db_find(db, bytes, "MC0", &e) != 0) return -5;
    out->mc0_addr = e.addr;
    if (dagu_cmd_db_find(db, bytes, "SH0", &e) != 0) return -6;
    out->sh0_addr = e.addr;
    if (dagu_cmd_db_find(db, bytes, "ACV", &e) != 0) return -7;
    out->acv_addr = e.addr;
    if (dagu_cmd_db_find(db, bytes, "CN0", &e) != 0) return -8;
    out->cn0_addr = e.addr;
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif /* DAGU_CMD_DB_H */

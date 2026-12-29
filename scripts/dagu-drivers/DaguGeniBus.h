// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Pure-C Qualcomm QUPv3 GENI Serial Engine Transport Layer (I2C & SPI Master)
 * for Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC).
 *
 * Register offsets and bitfields verified directly against Linux mainline:
 *   - include/linux/soc/qcom/geni-se.h
 *   - drivers/i2c/busses/i2c-qcom-geni.c
 *   - drivers/spi/spi-geni-qcom.c
 *
 * Powers all dagu QUPv3 peripherals:
 *   - SE4  SPI (0x00990000): Himax HX83121 touch
 *   - SE11 I2C (0x00A8C000): KTZ8866A backlight (0x11)
 *   - SE9  I2C (0x00A84000): KTZ8866B backlight (0x11)
 *   - SE3  I2C (0x0098C000): CS35L41 TL (0x41), TR (0x43)
 *   - SE1  I2C (0x00984000): CS35L41 BR (0x40), BL (0x41)
 *   - SE2  I2C (0x00988000): Nanosic 803 keyboard dock (0x4C)
 *   - SE13/SE0 I2C (0x00A94000 / 0x00980000): Dual BQ27Z561 fuel gauges (0x55)
 *
 * Zero XNU kernel dependencies: builds identically in XNU IOKit and host tests.
 */
#ifndef DAGU_GENI_BUS_H
#define DAGU_GENI_BUS_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include "DaguTlmmSm8250.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Common GENI SE registers ---- */
#define GENI_REG_FORCE_DEFAULT     0x0020U
#define GENI_REG_STATUS            0x0040U
#define GENI_REG_SER_M_CLK_CFG     0x0048U
#define GENI_REG_SER_S_CLK_CFG     0x004CU
#define GENI_REG_FW_REVISION_RO    0x0068U
#define GENI_REG_DMA_MODE_EN       0x0258U
#define GENI_MAX_TRANS_LEN         0x00FFFFFFU
#define GENI_REG_M_CMD0            0x0600U
#define GENI_REG_M_CMD_CTRL        0x0604U
#define GENI_REG_M_IRQ_STATUS      0x0610U
#define GENI_REG_M_IRQ_EN          0x0614U
#define GENI_REG_M_IRQ_CLEAR       0x0618U
#define GENI_REG_TX_FIFO           0x0700U
#define GENI_REG_RX_FIFO           0x0780U
#define GENI_REG_TX_FIFO_STATUS    0x0800U
#define GENI_REG_RX_FIFO_STATUS    0x0804U
#define GENI_REG_TX_WATERMARK      0x080CU
#define GENI_REG_RX_WATERMARK      0x0810U
#define GENI_REG_HW_PARAM_0        0x0E24U
#define GENI_REG_HW_PARAM_1        0x0E28U

/* ---- GENI_FW_REVISION_RO protocol IDs ---- */
#define GENI_PROTO_NONE            0U
#define GENI_PROTO_SPI             1U
#define GENI_PROTO_UART            2U
#define GENI_PROTO_I2C             3U
#define GENI_FW_REV_PROTO_SHIFT    8U
#define GENI_FW_REV_PROTO_MASK     0xFFU

/* ---- GENI_STATUS / M_CMD0 / M_CMD_CTRL ---- */
#define GENI_STATUS_M_ACTIVE       (1U << 0)
#define GENI_M_OPCODE_SHIFT        27U
#define GENI_M_PARAMS_MASK         0x07FFFFFFU
#define GENI_M_CMD_CANCEL_BIT      (1U << 0)
#define GENI_M_CMD_ABORT_BIT       (1U << 1)

/* ---- GENI M_IRQ bits ---- */
#define GENI_M_IRQ_CMD_DONE        (1U << 0)
#define GENI_M_IRQ_CMD_OVERRUN     (1U << 1)
#define GENI_M_IRQ_ILLEGAL_CMD     (1U << 2)
#define GENI_M_IRQ_CMD_FAILURE     (1U << 3)
#define GENI_M_IRQ_CMD_CANCEL      (1U << 4)
#define GENI_M_IRQ_CMD_ABORT       (1U << 5)
#define GENI_M_IRQ_GP_0            (1U << 9)
#define GENI_M_IRQ_GP_1_NACK       (1U << 10)
#define GENI_M_IRQ_GP_3_BUS_PROTO  (1U << 12)
#define GENI_M_IRQ_GP_4_ARB_LOST   (1U << 13)
#define GENI_M_IRQ_RX_WATERMARK    (1U << 26)
#define GENI_M_IRQ_RX_LAST         (1U << 27)
#define GENI_M_IRQ_TX_WATERMARK    (1U << 30)

#define GENI_I2C_ERR_MASK (GENI_M_IRQ_CMD_OVERRUN | GENI_M_IRQ_ILLEGAL_CMD | GENI_M_IRQ_CMD_FAILURE | \
                           GENI_M_IRQ_GP_1_NACK | GENI_M_IRQ_GP_3_BUS_PROTO | GENI_M_IRQ_GP_4_ARB_LOST)
#define GENI_SPI_ERR_MASK (GENI_M_IRQ_CMD_OVERRUN | GENI_M_IRQ_ILLEGAL_CMD | GENI_M_IRQ_CMD_FAILURE)

/* ---- GENI FIFO status fields ---- */
#define GENI_TX_FIFO_WC_MASK       0x0FFFFFFFU
#define GENI_RX_FIFO_WC_MASK       0x01FFFFFFU
#define GENI_RX_LAST_BIT           (1U << 31)
#define GENI_RX_LAST_VALID_SHIFT   28U
#define GENI_RX_LAST_VALID_MASK    0x7U

/* ---- GENI I2C specific registers & opcodes ---- */
#define GENI_I2C_TX_TRANS_LEN      0x026CU
#define GENI_I2C_RX_TRANS_LEN      0x0270U
#define GENI_I2C_SCL_COUNTERS      0x0278U
#define GENI_I2C_OP_WRITE          0x1U
#define GENI_I2C_OP_READ           0x2U
#define GENI_I2C_OP_BUS_CLEAR      0x6U
#define GENI_I2C_PARAM_STRETCH     (1U << 2)
#define GENI_I2C_SLV_ADDR_SHIFT    9U
#define GENI_I2C_SLV_ADDR_MASK     0x7FU

/* ---- GENI SPI specific registers & opcodes ---- */
#define GENI_SPI_CPHA_REG          0x0224U
#define GENI_SPI_CPOL_REG          0x0230U
#define GENI_SPI_DEMUX_SEL         0x0250U
#define GENI_SPI_TRANS_CFG         0x025CU
#define GENI_SPI_WORD_LEN          0x0268U
#define GENI_SPI_TX_TRANS_LEN      0x026CU
#define GENI_SPI_RX_TRANS_LEN      0x0270U
#define GENI_SPI_CPHA_BIT          (1U << 0)
#define GENI_SPI_CPOL_BIT          (1U << 2)
#define GENI_SPI_CS_TOGGLE_BIT     (1U << 0) /* Linux spi-geni-qcom.c: CS_TOGGLE = BIT(0) */
#define GENI_SPI_OP_TX_ONLY        1U
#define GENI_SPI_OP_RX_ONLY        2U
#define GENI_SPI_OP_TX_RX          7U

/* Default polling bound (keeps unit tests fast and hardware timeouts deterministic) */
#define DAGU_GENI_POLL_LIMIT       20000U

typedef struct dagu_geni_se_info {
    uint32_t protocol;
    uint32_t tx_fifo_depth;
    uint32_t rx_fifo_depth;
} dagu_geni_se_info_t;

static inline uint32_t
dagu_geni_pack_le32(const uint8_t *src, size_t remain)
{
    uint32_t w = 0;
    size_t n = remain > 4U ? 4U : remain;
    for (size_t i = 0; i < n; i++) {
        w |= ((uint32_t)src[i]) << (i * 8U);
    }
    return w;
}

static inline void
dagu_geni_unpack_le32(uint32_t w, uint8_t *dst, size_t count)
{
    for (size_t i = 0; i < count && i < 4U; i++) {
        dst[i] = (uint8_t)((w >> (i * 8U)) & 0xFFU);
    }
}

static inline int
dagu_geni_probe_se(const dagu_mmio_ops_t *mmio, uint64_t se_base, dagu_geni_se_info_t *info)
{
    if (!mmio || !mmio->read32 || !info || se_base == 0ULL) return -1;
    uint32_t fw = mmio->read32(mmio->ctx, se_base + GENI_REG_FW_REVISION_RO);
    uint32_t p0 = mmio->read32(mmio->ctx, se_base + GENI_REG_HW_PARAM_0);
    uint32_t p1 = mmio->read32(mmio->ctx, se_base + GENI_REG_HW_PARAM_1);
    info->protocol = (fw >> GENI_FW_REV_PROTO_SHIFT) & GENI_FW_REV_PROTO_MASK;
    info->tx_fifo_depth = (p0 >> 16) & 0x3FU;
    info->rx_fifo_depth = (p1 >> 16) & 0x3FU;
    if (info->tx_fifo_depth == 0U) info->tx_fifo_depth = 16U;
    if (info->rx_fifo_depth == 0U) info->rx_fifo_depth = 16U;
    return 0;
}

static inline void
dagu_geni_abort_master(const dagu_mmio_ops_t *mmio, uint64_t se_base)
{
    mmio->write32(mmio->ctx, se_base + GENI_REG_M_CMD_CTRL, GENI_M_CMD_CANCEL_BIT);
    for (uint32_t i = 0; i < 200U; i++) {
        uint32_t irq = mmio->read32(mmio->ctx, se_base + GENI_REG_M_IRQ_STATUS);
        if (irq & (GENI_M_IRQ_CMD_CANCEL | GENI_M_IRQ_CMD_DONE)) {
            mmio->write32(mmio->ctx, se_base + GENI_REG_M_IRQ_CLEAR, irq);
            return;
        }
        if (mmio->delay_us) mmio->delay_us(mmio->ctx, 10U);
    }
    mmio->write32(mmio->ctx, se_base + GENI_REG_M_CMD_CTRL, GENI_M_CMD_ABORT_BIT);
    for (uint32_t i = 0; i < 200U; i++) {
        uint32_t irq = mmio->read32(mmio->ctx, se_base + GENI_REG_M_IRQ_STATUS);
        if (irq & GENI_M_IRQ_CMD_ABORT) {
            mmio->write32(mmio->ctx, se_base + GENI_REG_M_IRQ_CLEAR, irq);
            return;
        }
        if (mmio->delay_us) mmio->delay_us(mmio->ctx, 10U);
    }
}

/* ==================== GENI I2C Master ==================== */

static inline int
dagu_geni_i2c_write(const dagu_mmio_ops_t *mmio, uint64_t se_base, uint8_t addr7,
                    const uint8_t *tx, size_t len, int stretch)
{
    if (!mmio || !mmio->read32 || !mmio->write32 || !tx || len == 0U || len > GENI_MAX_TRANS_LEN || se_base == 0ULL) return -1;

    mmio->write32(mmio->ctx, se_base + GENI_REG_DMA_MODE_EN, 0U);
    mmio->write32(mmio->ctx, se_base + GENI_REG_M_IRQ_CLEAR, 0xFFFFFFFFU);
    mmio->write32(mmio->ctx, se_base + GENI_I2C_TX_TRANS_LEN, (uint32_t)len);

    uint32_t params = (((uint32_t)(addr7 & GENI_I2C_SLV_ADDR_MASK)) << GENI_I2C_SLV_ADDR_SHIFT);
    if (stretch) params |= GENI_I2C_PARAM_STRETCH;
    uint32_t cmd = (GENI_I2C_OP_WRITE << GENI_M_OPCODE_SHIFT) | (params & GENI_M_PARAMS_MASK);
    mmio->write32(mmio->ctx, se_base + GENI_REG_M_CMD0, cmd);

    size_t sent = 0;
    for (uint32_t iter = 0; iter < DAGU_GENI_POLL_LIMIT; iter++) {
        while (sent < len) {
            uint32_t tx_wc = mmio->read32(mmio->ctx, se_base + GENI_REG_TX_FIFO_STATUS) & GENI_TX_FIFO_WC_MASK;
            if (tx_wc >= 16U) break;
            uint32_t word = dagu_geni_pack_le32(tx + sent, len - sent);
            mmio->write32(mmio->ctx, se_base + GENI_REG_TX_FIFO, word);
            sent += (len - sent >= 4U) ? 4U : (len - sent);
        }

        uint32_t irq = mmio->read32(mmio->ctx, se_base + GENI_REG_M_IRQ_STATUS);
        if (irq & GENI_I2C_ERR_MASK) {
            mmio->write32(mmio->ctx, se_base + GENI_REG_M_IRQ_CLEAR, irq);
            dagu_geni_abort_master(mmio, se_base);
            return (irq & GENI_M_IRQ_GP_1_NACK) ? -10 : -11;
        }
        if (irq & GENI_M_IRQ_CMD_DONE) {
            mmio->write32(mmio->ctx, se_base + GENI_REG_M_IRQ_CLEAR, irq);
            return (sent == len) ? 0 : -12;
        }
        if (mmio->delay_us) mmio->delay_us(mmio->ctx, 5U);
    }
    dagu_geni_abort_master(mmio, se_base);
    return -13;
}

static inline int
dagu_geni_i2c_read(const dagu_mmio_ops_t *mmio, uint64_t se_base, uint8_t addr7,
                   uint8_t *rx, size_t len)
{
    if (!mmio || !mmio->read32 || !mmio->write32 || !rx || len == 0U || len > GENI_MAX_TRANS_LEN || se_base == 0ULL) return -1;

    mmio->write32(mmio->ctx, se_base + GENI_REG_DMA_MODE_EN, 0U);
    mmio->write32(mmio->ctx, se_base + GENI_REG_M_IRQ_CLEAR, 0xFFFFFFFFU);
    mmio->write32(mmio->ctx, se_base + GENI_I2C_RX_TRANS_LEN, (uint32_t)len);

    uint32_t params = (((uint32_t)(addr7 & GENI_I2C_SLV_ADDR_MASK)) << GENI_I2C_SLV_ADDR_SHIFT);
    uint32_t cmd = (GENI_I2C_OP_READ << GENI_M_OPCODE_SHIFT) | (params & GENI_M_PARAMS_MASK);
    mmio->write32(mmio->ctx, se_base + GENI_REG_M_CMD0, cmd);

    size_t got = 0;
    int cmd_done = 0;
    for (uint32_t iter = 0; iter < DAGU_GENI_POLL_LIMIT; iter++) {
        uint32_t rx_stat = mmio->read32(mmio->ctx, se_base + GENI_REG_RX_FIFO_STATUS);
        uint32_t wc = rx_stat & GENI_RX_FIFO_WC_MASK;
        uint32_t last_flag = (rx_stat & GENI_RX_LAST_BIT) ? 1U : 0U;
        uint32_t last_valid = (rx_stat >> GENI_RX_LAST_VALID_SHIFT) & GENI_RX_LAST_VALID_MASK;

        while (wc > 0U && got < len) {
            uint32_t w = mmio->read32(mmio->ctx, se_base + GENI_REG_RX_FIFO);
            size_t take = (wc == 1U && last_flag && last_valid > 0U && last_valid < 4U) ? (size_t)last_valid : 4U;
            if (take > len - got) take = len - got;
            dagu_geni_unpack_le32(w, rx + got, take);
            got += take;
            wc--;
        }

        uint32_t irq = mmio->read32(mmio->ctx, se_base + GENI_REG_M_IRQ_STATUS);
        if (irq & GENI_I2C_ERR_MASK) {
            mmio->write32(mmio->ctx, se_base + GENI_REG_M_IRQ_CLEAR, irq);
            dagu_geni_abort_master(mmio, se_base);
            return (irq & GENI_M_IRQ_GP_1_NACK) ? -10 : -11;
        }
        if (irq & GENI_M_IRQ_CMD_DONE) {
            mmio->write32(mmio->ctx, se_base + GENI_REG_M_IRQ_CLEAR, irq);
            cmd_done = 1;
        }
        if (cmd_done && got == len) {
            return 0;
        }
        if (mmio->delay_us) mmio->delay_us(mmio->ctx, 5U);
    }
    dagu_geni_abort_master(mmio, se_base);
    return -13;
}

/* Repeated-START I2C write-then-read (used by KTZ8866, CS35L41, BQ27Z561) */
static inline int
dagu_geni_i2c_write_read(const dagu_mmio_ops_t *mmio, uint64_t se_base, uint8_t addr7,
                         const uint8_t *tx, size_t tx_len, uint8_t *rx, size_t rx_len)
{
    if (!rx || rx_len == 0U || rx_len > GENI_MAX_TRANS_LEN) return -1;
    int rc = dagu_geni_i2c_write(mmio, se_base, addr7, tx, tx_len, 1);
    if (rc != 0) return rc;
    return dagu_geni_i2c_read(mmio, se_base, addr7, rx, rx_len);
}

static inline int
dagu_geni_i2c_reg8_write(const dagu_mmio_ops_t *mmio, uint64_t se_base, uint8_t addr7, uint8_t reg, uint8_t val)
{
    uint8_t buf[2] = { reg, val };
    return dagu_geni_i2c_write(mmio, se_base, addr7, buf, 2U, 0);
}

static inline int
dagu_geni_i2c_reg8_read(const dagu_mmio_ops_t *mmio, uint64_t se_base, uint8_t addr7, uint8_t reg, uint8_t *val)
{
    if (!val) return -1;
    return dagu_geni_i2c_write_read(mmio, se_base, addr7, &reg, 1U, val, 1U);
}

static inline int
dagu_geni_i2c_reg32be_write(const dagu_mmio_ops_t *mmio, uint64_t se_base, uint8_t addr7, uint32_t reg, uint32_t val)
{
    uint8_t buf[8] = {
        (uint8_t)((reg >> 24) & 0xFFU), (uint8_t)((reg >> 16) & 0xFFU),
        (uint8_t)((reg >> 8) & 0xFFU),  (uint8_t)(reg & 0xFFU),
        (uint8_t)((val >> 24) & 0xFFU), (uint8_t)((val >> 16) & 0xFFU),
        (uint8_t)((val >> 8) & 0xFFU),  (uint8_t)(val & 0xFFU),
    };
    return dagu_geni_i2c_write(mmio, se_base, addr7, buf, 8U, 0);
}

static inline int
dagu_geni_i2c_reg32be_read(const dagu_mmio_ops_t *mmio, uint64_t se_base, uint8_t addr7, uint32_t reg, uint32_t *val)
{
    uint8_t rbuf[4] = {
        (uint8_t)((reg >> 24) & 0xFFU), (uint8_t)((reg >> 16) & 0xFFU),
        (uint8_t)((reg >> 8) & 0xFFU),  (uint8_t)(reg & 0xFFU),
    };
    uint8_t out[4] = { 0, 0, 0, 0 };
    if (!val) return -1;
    int rc = dagu_geni_i2c_write_read(mmio, se_base, addr7, rbuf, 4U, out, 4U);
    if (rc != 0) return rc;
    *val = ((uint32_t)out[0] << 24) | ((uint32_t)out[1] << 16) | ((uint32_t)out[2] << 8) | (uint32_t)out[3];
    return 0;
}

/* ==================== GENI SPI Master ==================== */

static inline int
dagu_geni_spi_configure(const dagu_mmio_ops_t *mmio, uint64_t se_base,
                        uint32_t cs, int cpha, int cpol, uint32_t word_bits)
{
    if (!mmio || !mmio->write32 || se_base == 0ULL || word_bits < 4U || word_bits > 32U) return -1;
    mmio->write32(mmio->ctx, se_base + GENI_REG_DMA_MODE_EN, 0U);
    mmio->write32(mmio->ctx, se_base + GENI_SPI_DEMUX_SEL, cs & 0x3U);
    mmio->write32(mmio->ctx, se_base + GENI_SPI_CPHA_REG, cpha ? GENI_SPI_CPHA_BIT : 0U);
    mmio->write32(mmio->ctx, se_base + GENI_SPI_CPOL_REG, cpol ? GENI_SPI_CPOL_BIT : 0U);
    mmio->write32(mmio->ctx, se_base + GENI_SPI_WORD_LEN, (word_bits - 4U) & 0x3FFU);
    mmio->write32(mmio->ctx, se_base + GENI_SPI_TRANS_CFG, 0U); /* keep CS low for whole transfer */
    return 0;
}

static inline int
dagu_geni_spi_xfer(const dagu_mmio_ops_t *mmio, uint64_t se_base,
                   const uint8_t *tx, uint8_t *rx, size_t len)
{
    if (!mmio || !mmio->read32 || !mmio->write32 || len == 0U || len > GENI_MAX_TRANS_LEN || (!tx && !rx) || se_base == 0ULL) return -1;

    mmio->write32(mmio->ctx, se_base + GENI_REG_DMA_MODE_EN, 0U);
    mmio->write32(mmio->ctx, se_base + GENI_REG_M_IRQ_CLEAR, 0xFFFFFFFFU);
    uint32_t op = (tx && rx) ? GENI_SPI_OP_TX_RX : (tx ? GENI_SPI_OP_TX_ONLY : GENI_SPI_OP_RX_ONLY);
    if (tx) mmio->write32(mmio->ctx, se_base + GENI_SPI_TX_TRANS_LEN, (uint32_t)len);
    if (rx) mmio->write32(mmio->ctx, se_base + GENI_SPI_RX_TRANS_LEN, (uint32_t)len);
    mmio->write32(mmio->ctx, se_base + GENI_REG_M_CMD0, (op << GENI_M_OPCODE_SHIFT));

    size_t sent = tx ? 0U : len;
    size_t got  = rx ? 0U : len;
    for (uint32_t iter = 0; iter < DAGU_GENI_POLL_LIMIT; iter++) {
        while (sent < len) {
            uint32_t tx_wc = mmio->read32(mmio->ctx, se_base + GENI_REG_TX_FIFO_STATUS) & GENI_TX_FIFO_WC_MASK;
            if (tx_wc >= 16U) break;
            uint32_t word = dagu_geni_pack_le32(tx + sent, len - sent);
            mmio->write32(mmio->ctx, se_base + GENI_REG_TX_FIFO, word);
            sent += (len - sent >= 4U) ? 4U : (len - sent);
        }

        if (got < len) {
            uint32_t rx_stat = mmio->read32(mmio->ctx, se_base + GENI_REG_RX_FIFO_STATUS);
            uint32_t wc = rx_stat & GENI_RX_FIFO_WC_MASK;
            uint32_t last_flag = (rx_stat & GENI_RX_LAST_BIT) ? 1U : 0U;
            uint32_t last_valid = (rx_stat >> GENI_RX_LAST_VALID_SHIFT) & GENI_RX_LAST_VALID_MASK;
            while (wc > 0U && got < len) {
                uint32_t w = mmio->read32(mmio->ctx, se_base + GENI_REG_RX_FIFO);
                size_t take = (wc == 1U && last_flag && last_valid > 0U && last_valid < 4U) ? (size_t)last_valid : 4U;
                if (take > len - got) take = len - got;
                dagu_geni_unpack_le32(w, rx + got, take);
                got += take;
                wc--;
            }
        }

        uint32_t irq = mmio->read32(mmio->ctx, se_base + GENI_REG_M_IRQ_STATUS);
        if (irq & GENI_SPI_ERR_MASK) {
            mmio->write32(mmio->ctx, se_base + GENI_REG_M_IRQ_CLEAR, irq);
            dagu_geni_abort_master(mmio, se_base);
            return -20;
        }
        if ((irq & GENI_M_IRQ_CMD_DONE) && sent == len && got == len) {
            mmio->write32(mmio->ctx, se_base + GENI_REG_M_IRQ_CLEAR, irq);
            return 0;
        }
        if (mmio->delay_us) mmio->delay_us(mmio->ctx, 5U);
    }
    dagu_geni_abort_master(mmio, se_base);
    return -21;
}

#ifdef __cplusplus
}
#endif

#endif /* DAGU_GENI_BUS_H */

// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * Verified hardware contract for Xiaomi Pad 5 Pro 12.4 (dagu / 22081281AC, SM8250-AC).
 *
 * Every MMIO base, QUPv3 Serial Engine offset, I2C address, SPI parameter, and TLMM GPIO
 * below is sourced directly from:
 *   - LineageOS/android_kernel_xiaomi_sm8250 @ 6b34d24765327d746074c8e53b5ad0d24a51acc7
 *       dagu-sm8250-overlay.dts, dagu-sm8250.dtsi, dagu-audio-overlay.dtsi,
 *       dsi-panel-l81a-42-04-0a-video.dtsi, kona-qupv3.dtsi
 *   - Stock dagu HyperOS OS2.0.10.0.ULZCNXM xbl.elf uefiplat.cfg & bootimg/dagu.dtb
 */
#ifndef DAGU_BOARD_HARDWARE_H
#define DAGU_BOARD_HARDWARE_H

#include <stdint.h>

/* ---- SoC Core, GCC, TLMM, EPSS CPUFreq, TSENS & CmdDB (verified in bootimg/dagu.dtb) ---- */
#define DAGU_GCC_BASE             0x00100000ULL
#define DAGU_GCC_SIZE             0x001F0000ULL
#define DAGU_TLMM_WEST_BASE       0x0F100000ULL
#define DAGU_TLMM_SOUTH_BASE      0x0F500000ULL
#define DAGU_TLMM_NORTH_BASE      0x0F900000ULL
#define DAGU_GIC_DIST_BASE        0x17A00000ULL
#define DAGU_GIC_REDIST_BASE      0x17A60000ULL
#define DAGU_TIMEBASE_HZ          19200000U
#define DAGU_CMD_DB_BASE          0x80860000ULL  /* qcom,cmd-db reserved-memory */
#define DAGU_CMD_DB_SIZE          0x00020000ULL
#define DAGU_EPSS_SILVER_BASE     0x18591000ULL  /* qcom,cpufreq-hw-epss domain0 (4x A55) */
#define DAGU_EPSS_GOLD_BASE       0x18592000ULL  /* qcom,cpufreq-hw-epss domain1 (3x A77) */
#define DAGU_EPSS_PRIME_BASE      0x18593000ULL  /* qcom,cpufreq-hw-epss domain2 (1x A77 Prime) */
#define DAGU_EPSS_DOMAIN_SIZE     0x00001000ULL
#define DAGU_TSENS0_SROT_BASE     0x0C222000ULL  /* qcom,tsens24xx tsens0 */
#define DAGU_TSENS0_TM_BASE       0x0C263000ULL
#define DAGU_TSENS1_SROT_BASE     0x0C223000ULL  /* qcom,tsens24xx tsens1 */
#define DAGU_TSENS1_TM_BASE       0x0C265000ULL
#define DAGU_TSENS_TM_SIZE        0x00001000ULL

/* ---- Display (L81A Dual DSI 1600x2560 @ 120Hz) & Framebuffer ---- */
#define DAGU_FB_BASE              0x9C000000ULL
#define DAGU_FB_RESERVED_SIZE     0x02400000ULL
#define DAGU_PANEL_WIDTH          1600U
#define DAGU_PANEL_HEIGHT         2560U
#define DAGU_PANEL_BPP            32U
#define DAGU_PANEL_ROWBYTES       (DAGU_PANEL_WIDTH * 4U)
#define DAGU_PANEL_REFRESH_HZ     120U
#define DAGU_PANEL_RESET_GPIO     12U
#define DAGU_PANEL_ENP_GPIO       130U
#define DAGU_PANEL_ENN_GPIO       131U

/* ---- Adreno 650 GPU + GMU + RSCC + PDC + SMMU4K (verified in bootimg/dagu.dtb) ---- */
#define DAGU_GPU_CHIP_ID          0x06050002U    /* SM8250-AC (kona v2.1) Adreno 650.2 */
#define DAGU_GPU_KGSL_BASE        0x03D00000ULL
#define DAGU_GPU_KGSL_SIZE        0x00040000ULL
#define DAGU_GPU_GMU_BASE         0x03D6A000ULL
#define DAGU_GPU_GMU_SIZE         0x00030000ULL
#define DAGU_GPU_CC_BASE          0x03D90000ULL
#define DAGU_GPU_CC_SIZE          0x00009000ULL
#define DAGU_GPU_SMMU_BASE        0x03DA0000ULL
#define DAGU_GPU_SMMU_SIZE        0x00020000ULL  /* 128 KiB: 16 global pages + 16 CB pages (ArmSmmu4KProgram >= 0x20000) */
#define DAGU_GPU_RSCC_BASE        0x03DE0000ULL
#define DAGU_GPU_RSCC_SIZE        0x00010000ULL
#define DAGU_GPU_PDC_BASE         0x0B290000ULL
#define DAGU_GPU_PDC_SIZE         0x00010000ULL
#define DAGU_GPU_PDC_SEQ_BASE     0x0B490000ULL
#define DAGU_LLCC_BASE            0x09200000ULL  /* cache-controller@9200000 (qcom,llcc-v2) */
#define DAGU_LLCC_BCAST_BASE      0x09600000ULL  /* llcc_broadcast_base in bootimg/dagu.dtb */
#define DAGU_LLCC_BCAST_SIZE      0x00050000ULL
#define DAGU_GPU_IRQ_SPI          300U           /* kgsl_3d0_irq (<0x0 0x12c 0x4>) */
#define DAGU_GPU_HFI_IRQ          304U           /* GIC_SPI 0x130 */
#define DAGU_GPU_GMU_IRQ          305U           /* GIC_SPI 0x131 */
#define DAGU_GPU_STREAM_COUNT     4U             /* iommus <0x00 0x401> -> 0, 1, 0x400, 0x401 */
#define DAGU_GMU_STREAM_COUNT     2U             /* iommus <0x05 0x400> -> 5, 0x405 */

/* ---- UFS 3.1 Storage ---- */
#define DAGU_UFSHC_BASE           0x01D84000ULL
#define DAGU_UFSPHY_BASE          0x01D87000ULL
#define DAGU_USERDATA_FIRST_LBA   0x00290000ULL
#define DAGU_UFS_SECTOR_BYTES     4096U

/* ---- Touch: Himax HX83121 on QUPv3 SE4 SPI ---- */
#define DAGU_TOUCH_SPI_BASE       0x00990000ULL  /* qupv3_se4_spi */
#define DAGU_TOUCH_SPI_SIZE       0x00004000ULL
#define DAGU_TOUCH_SPI_IRQ        605U           /* GIC_SPI 605 */
#define DAGU_TOUCH_SPI_CS         0U
#define DAGU_TOUCH_SPI_MAX_HZ     4000000U
#define DAGU_TOUCH_SPI_CPHA       1U
#define DAGU_TOUCH_IRQ_GPIO       39U
#define DAGU_TOUCH_RST_GPIO       100U
#define DAGU_TOUCH_MAX_X          1600U
#define DAGU_TOUCH_MAX_Y          2560U
#define DAGU_TOUCH_REPORT_TYPE    1U

/* ---- Dual Backlight: KTZ8866A (SE11) + KTZ8866B (SE9) ---- */
#define DAGU_BL_A_I2C_BASE        0x00A8C000ULL  /* qupv3_se11_i2c */
#define DAGU_BL_A_I2C_IRQ         356U
#define DAGU_BL_B_I2C_BASE        0x00A84000ULL  /* qupv3_se9_i2c */
#define DAGU_BL_B_I2C_IRQ         354U
#define DAGU_BL_I2C_ADDR          0x11U
#define DAGU_BL_HWEN_GPIO         139U

/* ---- Wireless: QCA6390 Wi-Fi 6 (PCIe0) + Bluetooth 5.2 (SE5 4-wire UART) ---- */
#define DAGU_WIFI_PCIE0_BASE      0x01C00000ULL  /* PARF (0x3000) */
#define DAGU_WIFI_PCIE0_PARF_SIZE 0x00003000ULL
#define DAGU_WIFI_PCIE0_MHI_BASE  0x01C03000ULL  /* MHI  (0x1000) */
#define DAGU_WIFI_PCIE0_DBI_BASE  0x60000000ULL  /* DBI  (0x0F1D) */
#define DAGU_WIFI_PCIE0_ELBI_BASE 0x60000F20ULL  /* ELBI (0x00A8) */
#define DAGU_WIFI_PCIE0_ATU_BASE  0x60001000ULL  /* iATU (0x1000) */
#define DAGU_WIFI_PCIE0_CFG_BASE  0x60100000ULL  /* ECAM (0x100000) */
#define DAGU_WIFI_PCIE0_BAR_BASE  0x60300000ULL  /* MEM32 BAR0 aperture (0x03D00000) */
#define DAGU_WIFI_WLAN_EN_GPIO    20U
#define DAGU_WIFI_VDD_DIG_UV      950000U        /* pm8150_s6 */
#define DAGU_WIFI_VDD_RFA1_UV     2000000U       /* pm8150_s5 */
#define DAGU_BT_UART_BASE         0x00994000ULL  /* qupv3_se5_4uart */
#define DAGU_BT_UART_SIZE         0x00004000ULL
#define DAGU_BT_RST_GPIO          21U
#define DAGU_BT_SW_CTRL_GPIO      124U

/* ---- Quad Audio: 4x Cirrus CS35L41 (SE3 + SE1 I2C) + WCD938x ---- */
#define DAGU_AUDIO_SE3_I2C_BASE   0x0098C000ULL  /* qupv3_se3_i2c: TL (0x41), TR (0x43) */
#define DAGU_AUDIO_SE3_I2C_IRQ    604U
#define DAGU_AUDIO_SE1_I2C_BASE   0x00984000ULL  /* qupv3_se1_i2c: BR (0x40), BL (0x41) */
#define DAGU_AUDIO_SE1_I2C_IRQ    602U
#define DAGU_AMP_TL_ADDR          0x41U
#define DAGU_AMP_TL_RST_GPIO      78U
#define DAGU_AMP_TL_IRQ_GPIO      92U
#define DAGU_AMP_TR_ADDR          0x43U
#define DAGU_AMP_TR_RST_GPIO      144U
#define DAGU_AMP_TR_IRQ_GPIO      129U
#define DAGU_AMP_BR_ADDR          0x40U
#define DAGU_AMP_BR_RST_GPIO      6U
#define DAGU_AMP_BR_IRQ_GPIO      7U
#define DAGU_AMP_BL_ADDR          0x41U
#define DAGU_AMP_BL_RST_GPIO      62U
#define DAGU_AMP_BL_IRQ_GPIO      67U
#define DAGU_AMP_BST_PEAK_MA      4000U
#define DAGU_AMP_BST_IND_NH       1000U
#define DAGU_AMP_BST_CAP_UF       15U
#define DAGU_AMP_ASP_SDOUT_HIZ    3U
#define DAGU_AMP_TEMP_WARN_THRESH 3U

/* ---- Keyboard Dock: Nanosic 803 on QUPv3 SE2 I2C ---- */
#define DAGU_KBD_I2C_BASE         0x00988000ULL  /* qupv3_se2_i2c */
#define DAGU_KBD_I2C_IRQ          603U
#define DAGU_KBD_I2C_ADDR         0x4CU
#define DAGU_KBD_IRQ_GPIO         83U
#define DAGU_KBD_RST_GPIO         141U
#define DAGU_KBD_STATUS_GPIO      46U
#define DAGU_KBD_VDD_GPIO         127U
#define DAGU_KBD_SLEEP_GPIO       155U
#define DAGU_KBD_HALL_N_GPIO      110U
#define DAGU_KBD_HALL_S_GPIO      121U

/* ---- Dual Fuel Gauge: 2x TI BQ27Z561 (10000 mAh total) ---- */
#define DAGU_FG_MASTER_I2C_BASE   0x00A94000ULL  /* qupv3_se13_i2c */
#define DAGU_FG_SLAVE_I2C_BASE    0x00980000ULL  /* qupv3_se0_i2c */
#define DAGU_FG_I2C_ADDR          0x55U
#define DAGU_FG_CELL_DESIGN_UAH   5000000U
#define DAGU_FG_TOTAL_DESIGN_MAH  10000U

/* ---- USB-C Redriver: Parade PS5169 + DWC3 USB3/DP (verified in bootimg/dagu.dtb) ---- */
#define DAGU_USBC_PS5169_I2C_BASE 0x0088C000ULL  /* qupv3_se17_i2c (Wrap2 S3) */
#define DAGU_USBC_PS5169_ADDR     0x28U
#define DAGU_USBC_PS5169_EN_GPIO  69U
#define DAGU_USB0_DWC3_BASE       0x0A600000ULL  /* ssusb@a600000 / dwc3@a600000 */
#define DAGU_USB0_DWC3_SIZE       0x00100000ULL
#define DAGU_USB0_QMP_PHY_BASE    0x088E8000ULL  /* usb_qmp_dp_phy ssphy@88e8000 */
#define DAGU_USB0_IRQ             133U           /* GIC_SPI 0x85 */

#endif /* DAGU_BOARD_HARDWARE_H */

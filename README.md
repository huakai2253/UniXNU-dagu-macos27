# UniXNU-dagu (macOS 27.3 Local Port)

English follows the Chinese section.

这是小米平板 5 Pro 12.4（代号 **dagu**，中国区 Wi-Fi 机型 **22081281AC**，高通骁龙 870 / `SM8250-AC`）的本地 **macOS 27.3.1 移植仓库**（默认目标 `macos-27.3.1-26C91` / `Mac17,11`，通过设备本地 `os-profiles/macos-27.3.1-26C91/` 与 ARMv8.2-A 三层软件 PAC 兼容层运行 `xnu-12377.121.6`；保留 `--os 17` 传统 iPadOS 17.7.11 覆盖项）。

> **安全边界与当前阶段**
> - 本仓库在 **Windows + WSL2 (Ubuntu 24.04)** 完成离线代码实现、ASan/UBSan 仿真测试、AArch64 内核目标文件静态审计与 Mu-Silicium UEFI 实机镜像编译（`out/uefi/Mu-dagu-DEBUG.img`，内置图形化 `DaguBootMenuApp.efi`）。
> - **尚未在真机执行 macOS 27.3**：待官方正常解锁 Bootloader 后，须先使用 `scripts/dagu-device-toolkit.py` 通过 `fastboot boot` 临时引导探测 `userdata last_lba` 并提取本机专有固件，**严禁在未解锁或未实测分区表前刷写任何分区**。

This is the local **macOS 27.3.1 porting repository** for the Xiaomi Pad 5 Pro 12.4 (codename **dagu**, China-region Wi-Fi model **22081281AC**, SM8250-AC / Snapdragon 870). Primary target is `macos-27.3.1-26C91` (`Mac17,11`, `xnu-12377.121.6`) via a device-local OS profile and a 3-tier Software PAC layer for ARMv8.2-A (adapted from `7HE-W0R1D/UniXNU-pipa-macos27`); legacy `ipados-17.7.11-21H461` remains available under `[os_overrides]`.

---

## 硬件规格 / Hardware

| 项目 / Item | 规格 / Value |
| --- | --- |
| 设备 / Device | Xiaomi Pad 5 Pro 12.4 (`dagu`, `22081281AC`, China Wi-Fi) |
| SoC | Qualcomm SM8250-AC (Snapdragon 870), 4×A55 + 4×A77, Adreno 650 (670 MHz) |
| 显示 / Display | L81A 双 DSI IPS LCD，原生 `1600×2560 @ 120 Hz`（GOP `0x9C000000`, stride `6400`, `display-scale = 2`），双路 KTZ8866 I2C 背光（SE9/SE11 `0x11`） |
| 内存 / RAM | 6 GB / 8 GB / 12 GB SKU（当前本机实测 8 GB：`0x80000000 + 0x200000000`；其余 SKU 需实测） |
| 存储 / Storage | UFS 3.1（`0x1d84000` / PHY `0x1d87000`）；`userdata first_lba = 0x290000`, `lba_bytes = 4096`，`last_lba` 待真机 `sgdisk -p` 实测 |
| 触控与外设 / Input | Himax HX83121 SPI 10 指触控（SE4, IRQ TLMM 39）；Nanosic 803 磁吸键盘（SE2 `0x4c`）；霍尔盖板（TLMM 110/121） |
| 音频 / Audio | 4× Cirrus CS35L41 功放（SE3 `0x41/0x43` + SE1 `0x40/0x41`）+ LPASS Tertiary TDM 48 kHz |
| 无线 / Wireless | QCA6390 Wi-Fi 6 (PCIe0) + Bluetooth 5.2 (SE5 UART, 已提取验证 `htbtfw20.tlv` + `htnv20.bin`)；无蜂窝模块 (`not-applicable`) |
| 供电与接口 / Power & USB | 10,000 mAh 双电芯（双 TI BQ27Z561 电量计）+ 67 W PD；USB-C 3.2 Gen1 (DWC3 xHCI + Parade PS5169 DP Alt-Mode) |
| 目标系统 / Target OS | **macOS 27.3.1** (`macos-27.3.1-26C91`, `Mac17,11`, `xnu-12377.121.6`, 4 KiB 页表 + 3-tier SW-PAC) |

---

## 核心架构模块 / Architecture

| 模块 / Subsystem | 关键路径 / Key Paths | 当前实现状态 / Status |
| --- | --- | --- |
| **Mu-Silicium UEFI + 图形引导菜单** | `uefi-dagu/Platforms/Xiaomi/daguPkg/`, `scripts/dagu-bootmenu/`, `scripts/dagu-drivers/DaguBootGuard.h` | 本地 EDK2 `CLANGPDB` 已编出 `DaguBootMenuApp.efi` + `out/uefi/Mu-dagu-DEBUG.img`；含 A/B 槽位状态机、连续 2 次启动失败自动回滚（macOS 引导镜像须附带 `--unixnu` 嵌入 `UniXNUPkg` + `DarwinBootPkg`） |
| **3-Tier Software PAC** | `scripts/rewrite-arm64e-pac.py`, `scripts/dagu-swpac/`, `patches/xnu-12377/` | 离线 Mach-O/fileset 重写 + 运行时 trap-once 动态补丁 + EL0/EL1 模拟，单元测试通过 |
| **Adreno 650 双轨 Metal 栈（Legacy + TurnipMetalCore）** | `scripts/dagu-gpu/Adreno650/`, `scripts/dagu-gpu/TurnipMetalCore/`, `scripts/dagu-gpu/ArmSmmu4K/`, `scripts/dagu-gpu/A650Gmu.c`, `scripts/dagu-drivers/DaguGpuProbe.cpp`, `scripts/dagu-drivers/DaguDynamicScheduler.h` | `libAdreno650.a` 同时集成传统 `NativeAdrenoA650Pipeline`（默认）与 `TurnipMetalCore` 双轨内核桥（`dagu-gpu-driver=turnip`：Adreno 650 4-ring 抢占式 CP + 39b/36b 动态 `ArmSmmu4KPaged` 页表 + 运行时 `IOSurface` 符号解析 + 8 GB 内存预算调优，诚实关闭无硬件支持的 RTU）；ASan/UBSan `fake` + `a650` 全量契约测试与 AArch64 静态审计通过 |
| **9 项 XNU 板级驱动** | `scripts/dagu-drivers/Dagu*.cpp`, `scripts/build-dagu-drivers.py` | 0 静态 C++ 构造、0 FP/NEON、0 未解析 `dagu_*` 符号；含 GPU/DVFS、Himax 触控 HID、双路 KTZ8866 背光、Nanosic 键盘/霍尔、4×CS35L41 音频、QCA6390 BT/Wi-Fi、DWC3/PS5169 USB-C、双 BQ27Z561 电量计与 `DaguBoardRegistryService` |
| **macOS 27.3 用户态与 Overlay** | `scripts/dagu-userland/`, `scripts/build-dagu-userland.py`, `scripts/make-macos-data-seed-linux.py`, `scripts/build-macos27-metal-addon.py` | 3 个 LaunchDaemon（`dagu-firmware-loader`、`dagu-thermald`、`dagu-boot-healthy`）+ `org.dagu.gpu-perf-env`、`disabled.plist`（默认精简 17 项崩溃/高开销后台守护，可按参数恢复 Spotlight）、`firmware-manifest.json`、APFS Data 树合并与 `NGPUADD2` 打包 |
| **本地离线 A/B 增量更新器** | `scripts/dagu-updater/dagu-updater.py` | 支持 `.daguupd` SHA-256 校验、A/B 试启动、连续 2 次失败自动回滚、防篡改阻断 |
| **TWRP 风格触控 Recovery + 分区防火墙** | `scripts/dagu-recovery/` | 独立 ARM64 静态/动态 ELF（`out/dagu-recovery-ui-aarch64`），21+ 高通/小米底层 OEM 分区硬锁（`DaguPartitionGuard.h`），未实测 `last_lba` 强制拦截 |

---

## 本地构建与一键验证 / Local Build & Verification

在 WSL2 (Ubuntu 24.04) 环境下：

```bash
# 1. 运行全量 9 阶段验证与 AArch64 静态审计（ASan/UBSan + 驱动/用户态/BootMenu/Updater/Recovery + check-dagu + porting-record）
bash scripts/verify-all.sh

# 2. 单独运行 42 项结构与交叉一致性诊断
python3 scripts/check-dagu.py --verbose

# 3. 本地编译 Mu-Silicium UEFI 与图形引导菜单（输出 out/uefi/Mu-dagu-DEBUG.img）
./scripts/build-uefi-wsl.sh --build --uefi ./uefi-dagu --target DEBUG

# 4. 按需拉取 macOS 27.3.1 (26C91) IPSW 必需成员（无需下载完整 25.7 GiB 包；支持多线程断点续传与离线 AEA 解密）
python3 scripts/fetch-macos-ipsw-members.py list
python3 scripts/fetch-macos-ipsw-members.py fetch --small   # 仅拉取构建所需成员 (~33 MiB)
```

> **macOS 宿主步骤**：XNU 内核链接、IPSW 预链接与 `arm64e` Mach-O 签名（`build-dagu-userland.py --mode macos-arm64e`）须在 macOS 宿主（Xcode 工具链）下运行。

---

## 官方解锁后的真机联调流程 / Post-Unlock Bring-Up Flow

> 仅在通过官方途径完成 Bootloader 解锁后执行；前期一律使用 `fastboot boot` 临时引导，**不刷写分区**。

```bash
# 1. 探测真机实测 DRAM 大小、userdata last_lba（sgdisk -p）、触控 IC 与面板型号
python3 scripts/dagu-device-toolkit.py probe

# 2. 从本机提取真实专有固件（a650_gmu.bin / a650_sqe.fw / a650_zap.* / QCA6390 Wi-Fi 固件等）并生成 SHA-256 清单
python3 scripts/dagu-device-toolkit.py pull-firmware

# 3. 预检后通过 fastboot boot 临时引导（不触碰 boot_a / boot_b）
python3 scripts/dagu-device-toolkit.py safe-boot --dry-run
```

---

## 仍待真机实测的 TODO / Open On-Device TODOs

- `board.toml [userdata].last_lba`：须通过真机 `sgdisk -p /dev/block/sda` 实测（严禁复用 `elish` 或 `enuma` 数值）
- `proprietary-files.txt`：填入从本机提取的 Adreno 650 / QCA6390 / Himax 固件文件实测 SHA-256
- 真机验证 `qcom,msm-id` 修订号、触控 IC 批次（确认仅 Himax HX83121 或存在 NT36523 SKU）与音量下/电源键 GPIO 映射
- macOS 宿主完成完整 XNU 12377 + `libAdreno650.a` + `libDaguDrivers.a` 链接与真机 `fastboot boot` 首启

---

## 致谢与参考 / Sources & License

- [UniXNU/UniXNU](https://github.com/UniXNU/UniXNU)（Format 2 模板与官方构建框架）
- [7HE-W0R1D/UniXNU-pipa-macos27](https://github.com/7HE-W0R1D/UniXNU-pipa-macos27)（SM8250-AC macOS 27.3 与三层 SW-PAC 架构参考）
- [yzddmr6/onepluspad-2pro-macos](https://github.com/yzddmr6/onepluspad-2pro-macos)（macOS 27 ADT 键、服务精简、Boot Guard / Recovery 思路参考）
- [FFT-infra/UniXNU-sm8250-common](https://github.com/FFT-infra/UniXNU-sm8250-common) `@166235ec`、[LineageOS/android_kernel_xiaomi_sm8250](https://github.com/LineageOS/android_kernel_xiaomi_sm8250) `@6b34d247`、[MiCode/kernel_devicetree](https://github.com/MiCode/kernel_devicetree) `dagu-s-oss`、[Rinko-Studio/android_device_xiaomi_dagu](https://github.com/Rinko-Studio/android_device_xiaomi_dagu) `@66695fae`

Board files follow the official UniXNU device-template terms (`BSD-2-Clause-Patent`). Upstream Linux / Xiaomi DTS material is cited only and not vendored; OEM firmware blobs remain excluded from git.

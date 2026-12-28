# Third-Party Notices and Legal Compliance

This repository contains **open-source porting configurations, patches, drivers,
and build/verification tooling** for Xiaomi Pad 5 Pro 12.4 (`dagu`, SM8250-AC)
under the UniXNU framework.

## Legal & Proprietary Binary Boundary

- **No Apple proprietary software or binaries** (macOS IPSW, XNU binaries, Apple
  SDKs, or copyrighted Apple headers) are stored or redistributed in this
  repository.
- **No Xiaomi / Qualcomm OEM proprietary firmware blobs** (`xbl.elf`, `abl.elf`,
  DXE binaries, Adreno SQE/GMU/ZAP firmware, QCA6390 Wi-Fi/BT firmware, ADSP
  images) are stored or redistributed in this repository. All local caches and
  extracted blobs remain gitignored under `.cache/` and `uefi-dagu/`.
- **No unofficial bootloader unlock, EDL, firehose, or security bypass methods**
  are provided or endorsed. Device bring-up requires official bootloader unlock
  and firmware extracted from the user's own device or official OTA packages.
- Device platform seeds (`UNIXNU_UNIQUE_CHIP_ID`) and signing keys are never
  committed to git.

## Upstream Open-Source Components & Attributions

| Component / Directory | License | Upstream Source / Attribution |
| --- | --- | --- |
| Repository board configs, scripts, drivers, SW-PAC | `BSD-2-Clause-Patent` | Local dagu port & adaptations from `UniXNU/UniXNU`, `UniXNU/UniXNU-sheng`, and `7HE-W0R1D/UniXNU-pipa-macos27` |
| `scripts/dagu-gpu/Adreno650/` | `MIT` | `NativeAdreno` contributors (`scripts/dagu-gpu/Adreno650/LICENSE`) |
| `scripts/dagu-gpu/ArmSmmu4K/` | `MIT` | `ArmSmmu4K` contributors (`scripts/dagu-gpu/ArmSmmu4K/LICENSE`) |
| `scripts/dagu-ufs/` | `BSD-2-Clause` | `blu-sharky` (`scripts/dagu-ufs/LICENSE`) |
| `socs/sm8250/` | `BSD-2-Clause-Patent` | Adapted from `FFT-infra/UniXNU-sm8250-common` & `7HE-W0R1D/UniXNU-pipa-macos27` |
| macOS 27 ADT & daemon pruning patterns | `BSD-2-Clause-Patent` | Informed by `yzddmr6/onepluspad-2pro-macos` |
| Hardware MMIO / GPIO / DTS references | Public DTS / Linux kernel | Verified against `LineageOS/android_kernel_xiaomi_sm8250` and Linux kernel `a6xx` / `llcc-qcom` / `gpucc-sm8250` public sources |

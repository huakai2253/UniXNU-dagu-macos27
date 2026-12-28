# Device agent guide (dagu)

This repository owns the board DTS, peripheral wiring, component selections,
firmware inputs, partition layout, and packaging for **dagu** (Xiaomi Pad 5 Pro
12.4, China-region Wi-Fi, SM8250-AC, **macOS 27.3 / `macos-27.3-26C5035r`** with
3-tier Software PAC; legacy `ipados-17.7.11-21H461` retained under `os_overrides`).

This is a source/porting skeleton. Do not invent DRAM size or userdata GPT
geometry. Do not copy elish or enuma board wiring or measured partition
numbers. Do not write unofficial unlock, EDL, firehose or bypass steps, and
do not treat this tree as a flashable image while the bootloader is locked.

## Read first

Read this README and the following UniXNU documentation before changing the port:

| Task | Required reading |
| --- | --- |
| Every port | [Porting](https://unixnu.com/porting/), [device repository](https://unixnu.com/porting/device-repository), [component catalog](https://unixnu.com/reference/components), UniXNU `components.toml` |
| Hardware | [Device tree](https://unixnu.com/porting/device-tree), [matching](https://unixnu.com/drivers/device-tree-matching), selected SoC README, AGENTS, soc.toml and DTSI |
| Component | Its site page, README, catalog build command, dependencies and source |
| Kernel | [Source and patches](https://unixnu.com/xnu/source-and-patches), [patch reference](https://unixnu.com/xnu/patch-reference), selected OS profile |
| Images | [Prelink](https://unixnu.com/concepts/prelink), [payload](https://unixnu.com/concepts/payload), [UEFI](https://unixnu.com/porting/uefi-firmware) |
| Verification | [Building](https://unixnu.com/building), [bring-up](https://unixnu.com/porting/bring-up) |
| Migration | [Migration](https://unixnu.com/porting/migration) |

The SoC source is the local `socs/sm8250/` profile in `feeds.toml` (providing
both `patches/xnu-12377/series` for macOS 27.3 and `patches/xnu/series` for
legacy iPadOS 17). The primary OS profile is `macos-27.3-26C5035r` (`xnu-12377.121.6`,
4 KiB CPU page tables + `CONFIG_XNU_SW_PAC=y` 3-tier Software PAC adapted from
`7HE-W0R1D/UniXNU-pipa-macos27`). Legacy `--os 17` (`ipados-17.7.11-21H461`) is
kept under `[os_overrides."ipados-17.7.11-21H461"]`.

## Work

Search the catalog and inspect existing component interfaces before adding code.
Match hardware scope, OS ABI, and board dependencies. Shared SoC resources and
operations belong in the selected SoC repository. Reusable drivers and libraries
belong in their component repositories. Use canonical component IDs and preserve
runtime identifiers recorded in the catalog.

Keep TODOs in `board.toml`, `dts/dagu.dts`, `proprietary-files.txt` and
`porting.toml` until a value is measured on this board or found in a public
source that actually documents dagu. Arrays in `board.toml` replace inherited
arrays: keep complete component, fragment and patch-series lists in each
override.

Build and verify locally from WSL2 / Ubuntu Linux; every value the packaging script
needs comes from `board.toml` (`[package]`, `[os_overrides]`, the sections the steps read):

```sh
# Unified 9-stage verification + ASan/UBSan + AArch64 static audit + porting-record check
bash scripts/verify-all.sh

# Local Mu-Silicium UEFI + DaguBootMenuApp.efi build (outputs out/uefi/Mu-dagu-DEBUG.img)
./scripts/build-uefi-wsl.sh --build --uefi ./uefi-dagu --target DEBUG

# Packaging configuration check (legacy --os 17 or default macOS 27.3)
scripts/package.sh --check --os 17
```

The platform seed (`UNIXNU_UNIQUE_CHIP_ID`) and OEM firmware blobs are never committed
to git (`.cache/firmware/` and `uefi-dagu/Platforms/Xiaomi/daguPkg/Binaries/` are gitignored).
Local builds only — do not push or publish to GitHub unless explicitly requested.

For a Mu-Silicium initrd payload, include `UniXNURamDiskDxe`, DiskIoDxe and
FAT support in the firmware DSC and FDF. Follow
[required firmware integration](https://unixnu.com/porting/uefi-firmware#required-integration)
before building the firmware and boot image.

Record commands, revisions, output paths, results, and unresolved inputs.
Report hardware boot, storage, display, input, and GPU results separately.
Finish both new ports and migrations with the same
[repository checklist](https://unixnu.com/porting/device-repository#completion).
Follow [publication](https://unixnu.com/porting/device-repository#publish), add
the `unixnu` GitHub topic, and update the device revision in UniXNU's
`devices.toml` only through the official documentation contribution path.
Keep this README concise.

## Porting record

Read the device's `porting.toml` and the
[record guide](https://unixnu.com/porting/records) before implementation.
For storage, also read the [UFS guide](https://unixnu.com/porting/ufs).
Update each affected area's findings or evidence with its code change.
The documentation site renders this same record. Follow its schema and
completion levels for both maintainer and agent work.

Cellular is `not-applicable` on this Wi-Fi model.

## Local builds and boot diagnosis

Copy `unixnu.example.toml` to `unixnu.local.toml` in the main checkout and fill
in device inputs using the [configuration reference](https://unixnu.com/reference/configuration#local-build-inputs).
Read [boot arguments](https://unixnu.com/xnu/boot-arguments#apply-arguments)
before changing the command line. Rebuild the payload and boot image after
argument changes. Use the [green-bar diagnosis](https://unixnu.com/guide/debugging#green-bar)
for stalls at loader handoff. Record the last confirmed stage and relevant logs.

Host steps that need Xcode or macOS image tools must be run on macOS. This
skeleton was produced on Linux / GitHub.

## Hardware adaptation

Follow [Port a device](https://unixnu.com/porting/) in order. Read the
[driver adaptation checklist](https://unixnu.com/porting/drivers) before selecting
components. Follow each subsystem guide for board inputs, implementation paths,
archive integration and expected results. Include board-package services such as
brightness, buttons, Wi-Fi, DSP, battery and CPU frequency in the porting record.

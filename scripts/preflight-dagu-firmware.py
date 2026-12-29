#!/usr/bin/env python3
"""Preflight verification for the dagu Mu-Silicium UEFI firmware package.

Invoked automatically by `unixnu build firmware` (via board.toml [firmware] preflight)
or standalone before local WSL/Linux UEFI builds.

Checks:
  1. Resources/Configs/dagu.toml [uefi_fd] base/size match MemoryMapLib.c "UEFI FD".
  2. dagu.dsc UEFI stack PCDs match MemoryMapLib.c "UEFI Stack".
  3. dagu.dsc and dagu.fdf include required UniXNU/FAT/RAM-disk modules.
  4. Resources/DTBs/dagu.dtb is a valid compiled FDT (and matches bootimg/dagu.dtb).
  5. When HAS_VENDOR_BINARIES != 0, every Binaries/dagu/ INF and RawFile referenced
     by Include/DXE.inc and Include/RAW.inc exists on disk.
"""
import argparse
import hashlib
import os
import re
import struct
import sys
import tomllib
from pathlib import Path


def parse_defines(raw: str) -> dict[str, str]:
    result: dict[str, str] = {}
    for item in (raw or "").split(","):
        item = item.strip()
        if not item or "=" not in item:
            continue
        k, v = item.split("=", 1)
        result[k.strip()] = v.strip()
    return result


def extract_memmap_entry(text: str, name: str) -> tuple[int, int] | None:
    pattern = re.compile(
        r'\{\s*"' + re.escape(name) + r'"\s*,\s*(0x[0-9a-fA-F]+|\d+)\s*,\s*(0x[0-9a-fA-F]+|\d+)'
    )
    m = pattern.search(text)
    if not m:
        return None
    return int(m.group(1), 0), int(m.group(2), 0)


def extract_pcd_hex(text: str, pcd: str) -> int | None:
    m = re.search(re.escape(pcd) + r'\|\s*(0x[0-9a-fA-F]+|\d+)', text)
    return int(m.group(1), 0) if m else None


def check_fdt(path: Path) -> tuple[bool, str]:
    if not path.is_file():
        return False, f"missing DTB: {path}"
    data = path.read_bytes()
    if len(data) < 40 or data[:4] != b"\xd0\x0d\xfe\xed":
        return False, f"invalid FDT magic in {path}"
    totalsize = struct.unpack_from(">I", data, 4)[0]
    if totalsize != len(data):
        return False, f"FDT totalsize ({totalsize}) != file size ({len(data)}) in {path}"
    return True, hashlib.sha256(data).hexdigest()


def collect_vendor_refs(inc_path: Path, kind: str) -> list[str]:
    refs: list[str] = []
    if not inc_path.is_file():
        return refs
    in_custom_display = False
    for raw in inc_path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("!if") and "USE_CUSTOM_DISPLAY_DRIVER" in line:
            in_custom_display = True
            continue
        if line.startswith("!else") and in_custom_display:
            in_custom_display = False
            continue
        if line.startswith("!endif") and in_custom_display:
            in_custom_display = False
            continue
        if in_custom_display:
            continue
        if kind == "inf":
            m = re.match(r"INF\s+(Binaries/dagu/\S+\.inf)", line)
            if m:
                refs.append(m.group(1))
        elif kind == "raw":
            m = re.match(r"SECTION\s+RAW\s*=\s*(Binaries/dagu/\S+)", line)
            if m:
                refs.append(m.group(1))
    return refs


def main() -> int:
    parser = argparse.ArgumentParser(description="Preflight check for uefi-dagu firmware package.")
    parser.add_argument("--uefi", default=os.environ.get("UNIXNU_UEFI"), help="Path to uefi-dagu checkout")
    parser.add_argument("--device", default=os.environ.get("UNIXNU_DEVICE"), help="Path to UniXNU-dagu repo")
    parser.add_argument("--allow-no-vendor", action="store_true", help="Skip vendor Binaries/dagu existence check")
    parser.add_argument("--auto-fetch", action="store_true", help="Auto-download stock dagu xbl.elf via HTTP Range if Binaries/dagu is absent")
    parser.add_argument("--standalone", action="store_true", help="Check standalone UEFI mode (no UniXNU modules required)")
    args = parser.parse_args()

    device_root = Path(args.device).resolve() if args.device else Path(__file__).resolve().parents[1]
    uefi_root = Path(args.uefi).resolve() if args.uefi else (device_root / "uefi-dagu").resolve()
    if not uefi_root.is_dir():
        print(f"FAIL: uefi-dagu directory not found: {uefi_root}", file=sys.stderr)
        return 1

    defines = parse_defines(os.environ.get("UNIXNU_FIRMWARE_DEFINES", ""))
    allow_no_vendor = (
        args.allow_no_vendor
        or os.environ.get("ALLOW_NO_VENDOR", "0") == "1"
        or defines.get("HAS_VENDOR_BINARIES") == "0"
    )
    standalone = (
        args.standalone
        or os.environ.get("STANDALONE_UEFI", "0") == "1"
        or defines.get("STANDALONE_UEFI") == "1"
    )

    pkg = uefi_root / "Platforms/Xiaomi/daguPkg"
    cfg_path = uefi_root / "Resources/Configs/dagu.toml"
    dsc_path = pkg / "dagu.dsc"
    fdf_path = pkg / "dagu.fdf"
    memmap_path = pkg / "Library/MemoryMapLib/MemoryMapLib.c"
    dxe_inc = pkg / "Include/DXE.inc"
    apriori_inc = pkg / "Include/APRIORI.inc"
    raw_inc = pkg / "Include/RAW.inc"
    uefi_dtb = uefi_root / "Resources/DTBs/dagu.dtb"
    device_dtb = device_root / "bootimg/dagu.dtb"

    errors: list[str] = []
    warnings: list[str] = []

    for req in (cfg_path, dsc_path, fdf_path, memmap_path, dxe_inc, apriori_inc, raw_inc):
        if not req.is_file():
            errors.append(f"missing required file: {req}")

    if errors:
        for e in errors:
            print(f"FAIL: {e}", file=sys.stderr)
        return 1

    cfg = tomllib.loads(cfg_path.read_text(encoding="utf-8"))
    dsc_text = dsc_path.read_text(encoding="utf-8")
    fdf_text = fdf_path.read_text(encoding="utf-8")
    mem_text = memmap_path.read_text(encoding="utf-8")
    dxe_text = dxe_inc.read_text(encoding="utf-8")

    # 1. Check UEFI FD base/size consistency
    fd_cfg = cfg.get("uefi_fd", {})
    fd_base = fd_cfg.get("base")
    fd_size = fd_cfg.get("size")
    if fd_base is None or fd_size is None:
        errors.append("dagu.toml missing [uefi_fd] base or size")
    else:
        if fd_size % 0x1000 != 0:
            errors.append(f"dagu.toml [uefi_fd] size {fd_size:#x} is not 4 KiB aligned")
        mm_fd = extract_memmap_entry(mem_text, "UEFI FD")
        if mm_fd != (fd_base, fd_size):
            errors.append(
                f"UEFI FD mismatch: dagu.toml has ({fd_base:#x}, {fd_size:#x}) "
                f"but MemoryMapLib.c has {mm_fd}"
            )

    # 2. Check UEFI Stack consistency
    stack_base = extract_pcd_hex(dsc_text, "PcdCPUCoresStackBase")
    stack_size = extract_pcd_hex(dsc_text, "PcdCPUCorePrimaryStackSize")
    mm_stack = extract_memmap_entry(mem_text, "UEFI Stack")
    if mm_stack != (stack_base, stack_size):
        errors.append(
            f"UEFI Stack mismatch: dagu.dsc has ({stack_base}, {stack_size}) "
            f"but MemoryMapLib.c has {mm_stack}"
        )

    # 3. Check Display Reserved & DXE Heap 2 presence
    mm_disp = extract_memmap_entry(mem_text, "Display Reserved")
    if mm_disp != (0x9C000000, 0x02400000):
        warnings.append(f"Display Reserved is {mm_disp}, expected (0x9c000000, 0x2400000)")
    mm_heap2 = extract_memmap_entry(mem_text, "DXE Heap 2")
    if not mm_heap2:
        warnings.append("MemoryMapLib.c missing DXE Heap 2 (risk of DxeMain heap ASSERT on SM8250-AC)")

    # 4. Check required UniXNU + FAT/Disk modules
    required_dxe = [
        "MdeModulePkg/Universal/Disk/DiskIoDxe/DiskIoDxe.inf",
        "FatPkg/EnhancedFatDxe/Fat.inf",
    ]
    for mod in required_dxe:
        if mod not in dxe_text:
            errors.append(f"Include/DXE.inc missing required driver: {mod}")

    if not standalone:
        required_unixnu = [
            "UniXNUPkg/Application/UniXNU/UniXNU.inf",
            "UniXNUPkg/Driver/UniXNUDxe/UniXNUDxe.inf",
            "UniXNUPkg/Driver/UniXNURamDiskDxe/UniXNURamDiskDxe.inf",
            "UniXNUPkg/Driver/AdvancedLogDxe/AdvancedLogDxe.inf",
            "DarwinBootPkg/Driver/DarwinBoot.inf",
        ]
        for mod in required_unixnu:
            if mod not in dsc_text:
                errors.append(f"dagu.dsc missing required UniXNU module: {mod}")
            if f"INF {mod}" not in fdf_text:
                errors.append(f"dagu.fdf missing required UniXNU module: INF {mod}")

    # 5. Check DTB validity and match against device bootimg/dagu.dtb
    ok_dtb, dtb_info = check_fdt(uefi_dtb)
    if not ok_dtb:
        errors.append(dtb_info)
    elif device_dtb.is_file():
        ok_dev, dev_hash = check_fdt(device_dtb)
        if ok_dev and dev_hash != dtb_info:
            warnings.append(
                f"Resources/DTBs/dagu.dtb ({dtb_info[:12]}) differs from bootimg/dagu.dtb ({dev_hash[:12]})"
            )

    # 6. Check vendor DXE binaries (auto-fetch official dagu xbl.elf if requested)
    vendor_infs = collect_vendor_refs(dxe_inc, "inf")
    vendor_raws = collect_vendor_refs(raw_inc, "raw")
    missing_vendor = [rel for rel in vendor_infs + vendor_raws if not (uefi_root / rel).is_file()]
    # Opt-in auto-fetch only (never trigger surprise network downloads during offline checks)
    auto_fetch = args.auto_fetch or os.environ.get("UNIXNU_AUTO_FETCH_XBL", "0") == "1"
    if missing_vendor and not allow_no_vendor and auto_fetch:
        import subprocess
        xbl_cache = device_root / ".cache/firmware/xbl.elf"
        dl_script = device_root / "scripts/download-dagu-firmware.py"
        imp_script = device_root / "scripts/import-dagu-xbl.py"
        if dl_script.is_file() and imp_script.is_file():
            if not xbl_cache.is_file():
                print("Preflight: Binaries/dagu missing; range-downloading official dagu OS2.0.10.0 xbl.elf ...")
                subprocess.run([sys.executable, str(dl_script), "--partitions", "xbl", "--out-dir", str(xbl_cache.parent)], check=True)
            print("Preflight: unpacking dagu xbl.elf into Binaries/dagu ...")
            subprocess.run([sys.executable, str(imp_script), "--xbl", str(xbl_cache), "--uefi", str(uefi_root)], check=True)
            vendor_infs = collect_vendor_refs(dxe_inc, "inf")
            vendor_raws = collect_vendor_refs(raw_inc, "raw")
            missing_vendor = [rel for rel in vendor_infs + vendor_raws if not (uefi_root / rel).is_file()]
    if missing_vendor:
        if allow_no_vendor:
            warnings.append(
                f"{len(missing_vendor)} vendor files absent in Binaries/dagu/ "
                f"(allowed by HAS_VENDOR_BINARIES=0 / --allow-no-vendor; compile-smoke only, NOT device-bootable)"
            )
        else:
            errors.append(
                f"Missing {len(missing_vendor)} vendor files under {uefi_root / 'Binaries/dagu'} "
                f"(first: {missing_vendor[0]}). "
                "Import them from stock dagu xbl.elf via: "
                "python3 scripts/import-dagu-xbl.py --xbl <path/to/xbl.elf> --uefi <uefi-dagu>, "
                "or pass --allow-no-vendor / HAS_VENDOR_BINARIES=0 for a compile-smoke build."
            )

    for w in warnings:
        print(f"WARN: {w}", file=sys.stderr)
    if errors:
        for e in errors:
            print(f"FAIL: {e}", file=sys.stderr)
        return 1

    mode_str = "standalone" if standalone else "unixnu"
    vendor_str = "no-vendor-smoke" if (missing_vendor and allow_no_vendor) else f"{len(vendor_infs)} vendor DXEs + {len(vendor_raws)} raw files"
    print(f"PASS: dagu firmware preflight ({mode_str}, {vendor_str}, FD {fd_base:#x}+{fd_size:#x}, DTB {dtb_info[:12]})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

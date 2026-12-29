#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Extract and import proprietary vendor DXE drivers & RawFiles from a stock
Xiaomi Pad 5 Pro 12.4 (dagu) xbl.elf into uefi-dagu/Binaries/dagu/.

Includes a built-in pure-Python PI Firmware Volume (_FVH / FFS / LZMA Guided Section)
extractor, so NO .NET SDK or external UEFIReader binary is required on Windows, Linux,
or macOS! (External --uefi-dump or --uefireader remain supported as well.)

Usage examples:
  # 1. Pure-Python extraction directly from xbl.elf (zero external tools):
  python3 scripts/import-dagu-xbl.py --xbl .cache/firmware/xbl.elf --uefi uefi-dagu --update-proprietary-list

  # 2. Download xbl.elf from official Xiaomi CDN and import in one go:
  python3 scripts/download-dagu-firmware.py --partitions xbl --out-dir .cache/firmware
  python3 scripts/import-dagu-xbl.py --xbl .cache/firmware/xbl.elf --uefi uefi-dagu --update-proprietary-list

  # 3. Extract from a local Xiaomi fastboot ROM .tgz archive:
  python3 scripts/import-dagu-xbl.py --rom /path/to/dagu_images_OS2.0.10.0.ULZCNXM.tgz --uefi uefi-dagu
"""
from __future__ import annotations

import argparse
import hashlib
import json
import lzma
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import zlib
from pathlib import Path

# Vendor modules intentionally excluded from FVMAIN dispatch on SM8250-AC tablets:
#   - XBLCore / Sec / DxeCore: replaced by Mu-Silicium Sec + EDK II DxeMain
#   - FeatureEnablerDxe: triggers QseeComDxe TA assertion on SM8250-AC (unused by UniXNU)
#   - ResetRuntimeDxe: replaced by MdeModulePkg ResetSystemRuntimeDxe + DaguResetSystemLib
#   - Standard EDK II core drivers already built from source by Mu-Silicium
EXCLUDED_VENDOR_MODULES = {
    "XBLCore",
    "Sec",
    "DxeCore",
    "DxeMain",
    "PcdDxe",
    "CpuDxe",
    "RuntimeDxe",
    "SecurityStubDxe",
    "WatchdogTimer",
    "CapsuleRuntimeDxe",
    "ReportStatusCodeRouterRuntimeDxe",
    "StatusCodeHandlerRuntimeDxe",
    "VariableRuntimeDxe",
    "EmbeddedMonotonicCounter",
    "SimpleTextInOutSerial",
    "ResetRuntimeDxe",
    "ResetSystemRuntimeDxe",
    "RealTimeClockRuntimeDxe",
    "MetronomeDxe",
    "PrintDxe",
    "DevicePathDxe",
    "ConPlatformDxe",
    "ConSplitterDxe",
    "GraphicsConsoleDxe",
    "HiiDatabaseDxe",
    "ArmGicDxe",
    "ArmTimerDxe",
    "TimerDxe",
    "DiskIoDxe",
    "PartitionDxe",
    "Fat",
    "EnglishDxe",
    "UsbBusDxe",
    "UsbKbDxe",
    "UsbMassStorageDxe",
    "BdsDxe",
    "Bds",
    "SmbiosDxe",
    "AcpiTableDxe",
    "AcpiPlatformDxe",
    "FeatureEnablerDxe",
    "QcomBds",
    "Ebl",
    "Shell",
    "Fastboot",
    "LinuxLoader",
    "BootLinux",
    "MenuApp",
}

# Modules gated behind USE_CUSTOM_DISPLAY_DRIVER == 1 (disabled by default; SimpleFbDxe used)
CUSTOM_DISPLAY_MODULES = {
    "DisplayDxe",
    "CPRDxe",
}

# Core SM8250-AC Qualcomm vendor DXE allowlist for Mu-Silicium (matching proven enuma/dagu bring-up).
# When --all-vendor-dxes is not set, we stage all extracted modules into Binaries/dagu/ for inspection
# and dispatch the verified SM8250-AC hardware DXE set (preserving exact XBL APRIORI ordering).
RECOMMENDED_VENDOR_DXES = {
    "EnvDxe",
    "ScmDxe",
    "TzDxe",
    "ChipInfo",
    "SmemDxe",
    "ULogDxe",
    "NpaDxe",
    "CmdDbDxe",
    "PwrUtilsDxe",
    "RpmhDxe",
    "CPRDxe",
    "PdcDxe",
    "DALSys",
    "ClockDxe",
    "VcsDxe",
    "HALIOMMU",
    "HWIODxeDriver",
    "GpiDxe",
    "I2C",
    "SPI",
    "SPMI",
    "SdccDxe",
    "UFSDxe",
    "DALTLMM",
    "DisplayDxe",
    "PlatformInfoDxeDriver",
    "ButtonsDxe",
    "PmicDxe",
    "ChargerExDxe",
    "QcomChargerDxeLA",
    "UsbPwrCtrlDxe",
    "AdcDxe",
    "TsensDxe",
    "LimitsDxe",
    "DDRInfoDxe",
    "UsbfnDwc3Dxe",
    "XhciPciEmulation",
    "XhciDxe",
    "UsbMsdDxe",
    "UsbDeviceDxe",
    "UsbConfigDxe",
    "UsbInitDxe",
    "HashDxe",
    "CipherDxe",
    "MacDxe",
    "RngDxe",
    "PILDxe",
    "PILProxyDxe",
    "SPSSDxe",
    "ShmBridgeDxe",
}

# Core open-source EDK II / Mu-Silicium modules that stay in DXE.inc and APRIORI.inc
OPENSOURCE_DXE_HEAD = [
    "MdeModulePkg/Core/Dxe/DxeMain.inf",
    "MdeModulePkg/Universal/PCD/Dxe/Pcd.inf",
    "ArmPkg/Drivers/CpuDxe/CpuDxe.inf",
    "MdeModulePkg/Core/RuntimeDxe/RuntimeDxe.inf",
    "MdeModulePkg/Universal/SecurityStubDxe/SecurityStubDxe.inf",
    "MdeModulePkg/Universal/WatchdogTimerDxe/WatchdogTimer.inf",
    "MdeModulePkg/Universal/CapsuleRuntimeDxe/CapsuleRuntimeDxe.inf",
    "MdeModulePkg/Universal/ReportStatusCodeRouter/RuntimeDxe/ReportStatusCodeRouterRuntimeDxe.inf",
    "MdeModulePkg/Universal/StatusCodeHandler/RuntimeDxe/StatusCodeHandlerRuntimeDxe.inf",
    "MdeModulePkg/Universal/Variable/RuntimeDxe/VariableRuntimeDxe.inf",
    "EmbeddedPkg/EmbeddedMonotonicCounter/EmbeddedMonotonicCounter.inf",
    "EmbeddedPkg/SimpleTextInOutSerial/SimpleTextInOutSerial.inf",
    "MdeModulePkg/Universal/ResetSystemRuntimeDxe/ResetSystemRuntimeDxe.inf",
    "EmbeddedPkg/RealTimeClockRuntimeDxe/RealTimeClockRuntimeDxe.inf",
    "EmbeddedPkg/MetronomeDxe/MetronomeDxe.inf",
    "MdeModulePkg/Universal/PrintDxe/PrintDxe.inf",
    "MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf",
    "MdeModulePkg/Universal/Console/ConPlatformDxe/ConPlatformDxe.inf",
    "MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitterDxe.inf",
    "MdeModulePkg/Universal/Console/GraphicsConsoleDxe/GraphicsConsoleDxe.inf",
    "MdeModulePkg/Universal/HiiDatabaseDxe/HiiDatabaseDxe.inf",
    "ArmPkg/Drivers/ArmGicDxe/ArmGicDxe.inf",
    "ArmPkg/Drivers/TimerDxe/TimerDxe.inf",
    "MdeModulePkg/Universal/Disk/DiskIoDxe/DiskIoDxe.inf",
    "MdeModulePkg/Universal/Disk/PartitionDxe/PartitionDxe.inf",
    "FatPkg/EnhancedFatDxe/Fat.inf",
    "MdeModulePkg/Universal/Disk/UnicodeCollation/EnglishDxe/EnglishDxe.inf",
    "MdeModulePkg/Bus/Usb/UsbBusDxe/UsbBusDxe.inf",
    "MdeModulePkg/Bus/Usb/UsbKbDxe/UsbKbDxe.inf",
    "MdeModulePkg/Bus/Usb/UsbMassStorageDxe/UsbMassStorageDxe.inf",
    "MdeModulePkg/Universal/BdsDxe/BdsDxe.inf",
]

LZMA_GUID = "EE4E5898-3914-4259-9D6E-DC7BD79403CF"
GZIP_GUID = "1D301FE9-BE79-4353-91C2-D23BC959AE0C"
APRIORI_DXE_GUID = "FC510EE7-FFDC-11D4-BD41-0080C73C8881"


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def format_guid(raw: bytes) -> str:
    d1, d2, d3 = struct.unpack_from("<IHH", raw, 0)
    d4 = raw[8:16]
    return (
        f"{d1:08X}-{d2:04X}-{d3:04X}-"
        f"{d4[0]:02X}{d4[1]:02X}-"
        f"{d4[2]:02X}{d4[3]:02X}{d4[4]:02X}{d4[5]:02X}{d4[6]:02X}{d4[7]:02X}"
    )


def pe_module_type(pe_bytes: bytes, ffs_type: int) -> str:
    if ffs_type == 0x05:
        return "DXE_CORE"
    if ffs_type == 0x09:
        return "UEFI_APPLICATION"
    if len(pe_bytes) >= 0x40 and pe_bytes[:2] == b"MZ":
        pe_off = struct.unpack_from("<I", pe_bytes, 0x3C)[0]
        if pe_off + 24 + 70 <= len(pe_bytes) and pe_bytes[pe_off:pe_off + 4] == b"PE\x00\x00":
            subsystem = struct.unpack_from("<H", pe_bytes, pe_off + 24 + 68)[0]
            if subsystem == 12:
                return "DXE_RUNTIME_DRIVER"
            if subsystem == 10:
                return "UEFI_APPLICATION"
    return "DXE_DRIVER"


def _parse_sections(data: bytes, nested_fvs: list[bytes]) -> dict:
    pos = 0
    end = len(data)
    info: dict = {"pe32": None, "depex": None, "ui": None, "raw": None}
    while pos + 4 <= end:
        sz24 = data[pos] | (data[pos + 1] << 8) | (data[pos + 2] << 16)
        stype = data[pos + 3]
        if sz24 == 0xFFFFFF:
            if pos + 8 > end:
                break
            sec_size = struct.unpack_from("<I", data, pos + 4)[0]
            hdr_len = 8
        else:
            sec_size = sz24
            hdr_len = 4
        if sec_size < hdr_len or pos + sec_size > end:
            break
        payload = data[pos + hdr_len:pos + sec_size]
        if stype == 0x02 and len(payload) >= 20:
            # EFI_SECTION_GUID_DEFINED (LZMA or Qualcomm GZIP)
            guid = format_guid(payload[:16])
            data_off = struct.unpack_from("<H", payload, 16)[0]
            body = data[pos + data_off:pos + sec_size]
            decomp = None
            if guid == LZMA_GUID:
                try:
                    decomp = lzma.decompress(body)
                except lzma.LZMAError:
                    pass
            elif guid == GZIP_GUID or body[:2] == b"\x1f\x8b":
                try:
                    decomp = zlib.decompress(body, 16 + zlib.MAX_WBITS)
                except zlib.error:
                    pass
            if decomp is not None:
                sub = _parse_sections(decomp, nested_fvs)
                for k, v in sub.items():
                    if v is not None and info[k] is None:
                        info[k] = v
        elif stype == 0x17:
            # EFI_SECTION_FIRMWARE_VOLUME_IMAGE
            nested_fvs.append(payload)
        elif stype == 0x10 and info["pe32"] is None:
            info["pe32"] = payload
        elif stype == 0x13 and info["depex"] is None:
            info["depex"] = payload
        elif stype == 0x15 and info["ui"] is None:
            info["ui"] = payload.decode("utf-16le", errors="ignore").rstrip("\x00").strip()
        elif stype == 0x19 and info["raw"] is None:
            info["raw"] = payload
        pos = (pos + sec_size + 3) & ~3
    return info


def _parse_fv(fv_bytes: bytes, out_modules: dict, out_raws: list, apriori_guids: list):
    if len(fv_bytes) < 0x48 or fv_bytes[0x28:0x2C] != b"_FVH":
        return
    fv_len = struct.unpack_from("<Q", fv_bytes, 0x20)[0]
    hdr_len = struct.unpack_from("<H", fv_bytes, 0x30)[0]
    ext_off = struct.unpack_from("<H", fv_bytes, 0x34)[0]
    if ext_off != 0 and ext_off + 20 <= len(fv_bytes):
        ext_size = struct.unpack_from("<I", fv_bytes, ext_off + 16)[0]
        pos = (ext_off + ext_size + 7) & ~7
    else:
        pos = (hdr_len + 7) & ~7
    limit = min(len(fv_bytes), fv_len)
    nested_fvs: list[bytes] = []

    while pos + 24 <= limit:
        hdr = fv_bytes[pos:pos + 24]
        if hdr == b"\xff" * 24 or hdr == b"\x00" * 24:
            break
        guid = format_guid(hdr[:16])
        ftype = hdr[18]
        attrs = hdr[19]
        sz24 = hdr[20] | (hdr[21] << 8) | (hdr[22] << 16)
        if (attrs & 0x01) and pos + 32 <= limit:
            ffs_hdr_len = 32
            ffs_size = struct.unpack_from("<Q", fv_bytes, pos + 24)[0]
        else:
            ffs_hdr_len = 24
            ffs_size = sz24
        if ffs_size < ffs_hdr_len or pos + ffs_size > limit:
            break
        body = fv_bytes[pos + ffs_hdr_len:pos + ffs_size]
        if ftype != 0xF0:  # skip FFS_PAD
            if guid == APRIORI_DXE_GUID:
                sec = _parse_sections(body, nested_fvs)
                raw = sec["raw"] or body
                for off in range(0, len(raw) - 15, 16):
                    apriori_guids.append(format_guid(raw[off:off + 16]))
            else:
                sec = _parse_sections(body, nested_fvs)
                if sec["pe32"] is not None:
                    name = sec["ui"] or f"Module_{guid[:8]}"
                    name = re.sub(r"[^A-Za-z0-9_.-]", "_", name)
                    if name in ("", ".", "..") or ".." in name:
                        name = f"Module_{guid[:8]}"
                    mtype = pe_module_type(sec["pe32"], ffs_type=ftype)
                    out_modules[guid] = {
                        "name": name,
                        "guid": guid,
                        "module_type": mtype,
                        "pe32": sec["pe32"],
                        "depex": sec["depex"],
                    }
                elif sec["raw"] is not None and ftype in (0x01, 0x02):
                    ui = sec["ui"] or f"Raw_{guid[:8]}.bin"
                    ui = re.sub(r'["\r\n\\]', "_", ui)
                    if ui in ("", ".", "..") or ".." in ui:
                        ui = f"Raw_{guid[:8]}.bin"
                    out_raws.append((guid, ui, sec["raw"]))
        pos = (pos + ffs_size + 7) & ~7

    for nfv in nested_fvs:
        _parse_fv(nfv, out_modules, out_raws, apriori_guids)


def extract_xbl_pure_python(xbl_path: Path, dump_dir: Path) -> Path:
    """Pure-Python Qualcomm xbl.elf UEFI Firmware Volume unpacker."""
    data = xbl_path.read_bytes()
    if dump_dir.exists():
        shutil.rmtree(dump_dir)
    dump_dir.mkdir(parents=True, exist_ok=True)

    # Scan for every top-level _FVH header (40 bytes before "_FVH")
    out_modules: dict[str, dict] = {}
    out_raws: list[tuple[str, str, bytes]] = []
    apriori_guids: list[str] = []

    idx = 0
    fv_hits = 0
    while True:
        hit = data.find(b"_FVH", idx)
        if hit < 0:
            break
        if hit >= 0x28:
            fv_start = hit - 0x28
            fv_len = struct.unpack_from("<Q", data, fv_start + 0x20)[0]
            if 0x100 <= fv_len <= len(data) - fv_start:
                fv_hits += 1
                _parse_fv(data[fv_start:fv_start + fv_len], out_modules, out_raws, apriori_guids)
        idx = hit + 4

    if not out_modules:
        raise SystemExit(f"FAIL: no UEFI modules extracted from {xbl_path} (_FVH hits={fv_hits})")

    # Write extracted modules in flat <Mod>/<Mod>.{inf,efi,depex} layout
    used_names: set[str] = set()
    guid_to_name: dict[str, str] = {}
    for guid, mod in out_modules.items():
        name = mod["name"]
        if name in used_names:
            name = f"{name}_{guid[:8]}"
        used_names.add(name)
        guid_to_name[guid] = name
        mdir = dump_dir / name
        mdir.mkdir(parents=True, exist_ok=True)
        (mdir / f"{name}.efi").write_bytes(mod["pe32"])
        bins = [f"  PE32|{name}.efi|*"]
        if mod["depex"] is not None:
            (mdir / f"{name}.depex").write_bytes(mod["depex"])
            bins.insert(0, f"  DXE_DEPEX|{name}.depex|*")
        inf_text = (
            "[Defines]\n"
            "  INF_VERSION                    = 0x0001001B\n"
            f"  BASE_NAME                      = {name}\n"
            f"  FILE_GUID                      = {guid}\n"
            f"  MODULE_TYPE                    = {mod['module_type']}\n"
            "  VERSION_STRING                 = 1.0\n\n"
            "[Binaries.AARCH64]\n"
            + "\n".join(bins)
            + "\n"
        )
        (mdir / f"{name}.inf").write_text(inf_text, encoding="utf-8")

    # Write RawFiles and RAW.inc metadata
    raw_dir = dump_dir / "RawFiles"
    raw_dir.mkdir(parents=True, exist_ok=True)
    raw_inc_lines = []
    seen_raw_names: set[str] = set()
    for guid, ui, content in out_raws:
        fname = Path(ui.replace("\\", "/")).name
        if not fname:
            fname = f"Raw_{guid[:8]}.bin"
        if fname in seen_raw_names:
            fname = f"{guid[:8]}_{fname}"
        seen_raw_names.add(fname)
        (raw_dir / fname).write_bytes(content)
        raw_inc_lines += [
            f"FILE FREEFORM = {guid} {{",
            f'  SECTION UI = "{ui}"',
            f"  SECTION RAW = RawFiles/{fname}",
            "}",
            "",
        ]
    (dump_dir / "RAW.inc").write_text("\n".join(raw_inc_lines), encoding="utf-8")

    # Write APRIORI.inc from EFI_APRIORI_FILE_NAME_GUID
    ap_lines = ["APRIORI DXE {"]
    for g in apriori_guids:
        if g in guid_to_name:
            n = guid_to_name[g]
            ap_lines.append(f"  INF Binaries/dagu/{n}/{n}.inf")
    ap_lines.append("}")
    (dump_dir / "APRIORI.inc").write_text("\n".join(ap_lines) + "\n", encoding="utf-8")

    print(
        f"Pure-Python XBL unpack: {fv_hits} top-level FV(s), "
        f"{len(out_modules)} PE32 modules, {len(out_raws)} RawFiles, {len(apriori_guids)} APRIORI entries"
    )
    return dump_dir


def extract_xbl_from_rom(rom_path: Path, cache_dir: Path) -> Path:
    cache_dir.mkdir(parents=True, exist_ok=True)
    if rom_path.is_dir():
        for cand in ("images/xbl.elf", "images/xbl_a.elf", "xbl.elf", "xbl_a.elf"):
            p = rom_path / cand
            if p.is_file():
                out = cache_dir / "xbl.elf"
                shutil.copy2(p, out)
                return out
        raise SystemExit(f"FAIL: could not find xbl.elf inside directory {rom_path}")

    if not rom_path.is_file():
        raise SystemExit(f"FAIL: ROM path does not exist: {rom_path}")

    with tarfile.open(rom_path, "r:*") as tf:
        target = None
        for member in tf.getmembers():
            base = Path(member.name).name.lower()
            if base in ("xbl.elf", "xbl_a.elf") and member.isfile():
                target = member
                break
        if target is None:
            raise SystemExit(f"FAIL: no xbl.elf / xbl_a.elf member found in {rom_path}")
        out = cache_dir / "xbl.elf"
        with tf.extractfile(target) as src, out.open("wb") as dst:
            shutil.copyfileobj(src, dst)
        print(f"Extracted {target.name} -> {out} (sha256 {sha256_file(out)})")
        return out


def verify_uefiplat_cfg(dump_dir: Path, dagu_pkg: Path) -> tuple[int, int, int, int]:
    cfgs = list(dump_dir.rglob("uefiplat.cfg"))
    if not cfgs:
        print("WARN: uefiplat.cfg not found in dump; skipping memory/config cross-check.")
        return 0, 0, 0, 0

    cfg_text = cfgs[0].read_text(encoding="utf-8", errors="replace")
    mem_text = (dagu_pkg / "Library/MemoryMapLib/MemoryMapLib.c").read_text(encoding="utf-8")
    cmap_text = (dagu_pkg / "Library/ConfigurationMapLib/ConfigurationMapLib.c").read_text(encoding="utf-8")

    section = None
    mem_checked = mem_mismatch = 0
    cfg_checked = cfg_mismatch = 0
    for raw in cfg_text.splitlines():
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        if line.startswith("[") and line.endswith("]"):
            section = line[1:-1].strip()
            continue
        if section == "MemoryMap":
            parts = [p.strip() for p in line.split(",")]
            if len(parts) >= 3 and parts[0].lower().startswith("0x") and parts[1].lower().startswith("0x"):
                base = int(parts[0], 16)
                size = int(parts[1], 16)
                label = parts[2].strip('"')
                m = re.search(
                    r'\{\s*"' + re.escape(label) + r'"\s*,\s*(0x[0-9a-fA-F]+)\s*,\s*(0x[0-9a-fA-F]+)',
                    mem_text,
                )
                if m:
                    mem_checked += 1
                    eb, es = int(m.group(1), 16), int(m.group(2), 16)
                    if (eb, es) != (base, size):
                        print(f"WARN: MemoryMap '{label}' differs: xbl={base:#x}+{size:#x} vs MemoryMapLib={eb:#x}+{es:#x}")
                        mem_mismatch += 1
        elif section == "ConfigParameters" and "=" in line:
            key, val_s = [x.strip() for x in line.split("=", 1)]
            val_s = val_s.split()[0].rstrip(",")
            try:
                val = int(val_s, 0)
            except ValueError:
                continue
            m = re.search(r'\{\s*"' + re.escape(key) + r'"\s*,\s*(0x[0-9a-fA-F]+|\d+)\s*\}', cmap_text)
            if m:
                cfg_checked += 1
                ev = int(m.group(1), 0)
                if ev != val:
                    print(f"WARN: ConfigParameter '{key}' differs: xbl={val:#x} vs ConfigurationMapLib={ev:#x}")
                    cfg_mismatch += 1

    print(
        f"Verified uefiplat.cfg: MemoryMap {mem_checked} rows ({mem_mismatch} mismatches), "
        f"ConfigParameters {cfg_checked} params ({cfg_mismatch} mismatches)"
    )
    return mem_checked, mem_mismatch, cfg_checked, cfg_mismatch


def parse_apriori_order(dump_dir: Path) -> list[str]:
    for cand in dump_dir.rglob("APRIORI.inc"):
        order: list[str] = []
        for line in cand.read_text(encoding="utf-8", errors="replace").splitlines():
            m = re.search(r"INF\s+\S+/([^/\s]+)\.inf", line)
            if m:
                order.append(m.group(1))
        if order:
            return order
    return []


def parse_raw_entries(dump_dir: Path) -> list[tuple[str, str, Path]]:
    entries: list[tuple[str, str, Path]] = []
    raw_files = {p.name: p for p in dump_dir.rglob("*") if p.is_file() and p.parent.name.lower() in ("rawfiles", "raw")}
    for inc in list(dump_dir.rglob("DXE.inc")) + list(dump_dir.rglob("RAW.inc")):
        text = inc.read_text(encoding="utf-8", errors="replace")
        for m in re.finditer(r"FILE\s+FREEFORM\s*=\s*([0-9A-Fa-f-]+)\s*\{([^}]*)\}", text, re.DOTALL):
            guid = m.group(1).upper()
            body = m.group(2)
            ui_m = re.search(r'SECTION\s+UI\s*=\s*"([^"]+)"', body)
            raw_m = re.search(r"SECTION\s+RAW\s*=\s*(\S+)", body)
            if not raw_m:
                continue
            raw_name = Path(raw_m.group(1).replace("\\", "/")).name
            ui_name = ui_m.group(1) if ui_m else raw_name
            src = raw_files.get(raw_name)
            if src and src.is_file():
                entries.append((guid, ui_name, src))
    seen = set()
    unique = []
    for item in entries:
        key = (item[0], item[1])
        if key not in seen:
            seen.add(key)
            unique.append(item)
    return unique


def stage_vendor_modules(dump_dir: Path, dest_dir: Path) -> tuple[list[str], list[tuple[str, str, str]], dict[str, str]]:
    if dest_dir.exists():
        shutil.rmtree(dest_dir)
    dest_dir.mkdir(parents=True, exist_ok=True)
    raw_dest = dest_dir / "RawFiles"
    raw_dest.mkdir(parents=True, exist_ok=True)

    staged_modules: list[str] = []
    hashes: dict[str, str] = {}

    for inf in sorted(dump_dir.rglob("*.inf")):
        mod_name = inf.stem
        src_dir = inf.parent
        mod_dest = dest_dir / mod_name
        if mod_dest.exists():
            continue
        mod_dest.mkdir(parents=True, exist_ok=True)
        for child in src_dir.iterdir():
            if child.is_file():
                out = mod_dest / child.name
                shutil.copy2(child, out)
                hashes[f"Binaries/dagu/{mod_name}/{child.name}"] = sha256_file(out)
        staged_modules.append(mod_name)

    staged_raws: list[tuple[str, str, str]] = []
    for guid, ui_name, src in parse_raw_entries(dump_dir):
        out = raw_dest / src.name
        shutil.copy2(src, out)
        rel = f"Binaries/dagu/RawFiles/{src.name}"
        hashes[rel] = sha256_file(out)
        staged_raws.append((guid, ui_name, rel))

    return staged_modules, staged_raws, hashes


def write_include_files(
    dagu_pkg: Path,
    modules: list[str],
    apriori_order: list[str],
    raws: list[tuple[str, str, str]],
    include_all_vendor: bool = False,
) -> list[str]:
    inc_dir = dagu_pkg / "Include"
    inc_dir.mkdir(parents=True, exist_ok=True)

    if include_all_vendor:
        active_vendor = [m for m in modules if m not in EXCLUDED_VENDOR_MODULES]
    else:
        # Use curated SM8250-AC hardware DXE set when available, falling back to all non-excluded modules
        curated = [m for m in modules if m in RECOMMENDED_VENDOR_DXES and m not in EXCLUDED_VENDOR_MODULES]
        active_vendor = curated if curated else [m for m in modules if m not in EXCLUDED_VENDOR_MODULES]

    normal_vendor = [m for m in active_vendor if m not in CUSTOM_DISPLAY_MODULES]
    display_vendor = [m for m in active_vendor if m in CUSTOM_DISPLAY_MODULES]

    # 1. DXE.inc
    dxe_lines = [
        "# Auto-generated by scripts/import-dagu-xbl.py from stock dagu xbl.elf.",
        f"# Active vendor DXEs: {len(active_vendor)} (of {len(modules)} staged in Binaries/dagu/)",
        "",
    ]
    for mod in OPENSOURCE_DXE_HEAD:
        dxe_lines.append(f"  INF {mod}")
    dxe_lines.append("")
    dxe_lines.append("!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1 && $(HAS_VENDOR_BINARIES) == 1")
    for mod in display_vendor:
        dxe_lines.append(f"  INF Binaries/dagu/{mod}/{mod}.inf")
    dxe_lines.append("!else")
    dxe_lines.append("  INF SiliciumPkg/Drivers/SimpleFbDxe/SimpleFbDxe.inf")
    dxe_lines.append("!endif")
    dxe_lines.append("")
    dxe_lines.append("!if $(HAS_VENDOR_BINARIES) == 1")
    for mod in normal_vendor:
        dxe_lines.append(f"  INF Binaries/dagu/{mod}/{mod}.inf")
    dxe_lines.append("!endif")
    (inc_dir / "DXE.inc").write_text("\n".join(dxe_lines) + "\n", encoding="utf-8")

    # 2. APRIORI.inc
    active_set = set(active_vendor)
    apriori_vendor = [m for m in apriori_order if m in active_set] if apriori_order else list(active_vendor)
    ap_lines = [
        "# Auto-generated by scripts/import-dagu-xbl.py from stock dagu xbl.elf.",
        "APRIORI DXE {",
        "  INF MdeModulePkg/Core/Dxe/DxeMain.inf",
        "  INF MdeModulePkg/Universal/PCD/Dxe/Pcd.inf",
        "  INF MdeModulePkg/Universal/ReportStatusCodeRouter/RuntimeDxe/ReportStatusCodeRouterRuntimeDxe.inf",
        "  INF MdeModulePkg/Universal/StatusCodeHandler/RuntimeDxe/StatusCodeHandlerRuntimeDxe.inf",
        "  INF MdeModulePkg/Core/RuntimeDxe/RuntimeDxe.inf",
        "  INF ArmPkg/Drivers/CpuDxe/CpuDxe.inf",
        "  INF ArmPkg/Drivers/ArmGicDxe/ArmGicDxe.inf",
        "  INF EmbeddedPkg/MetronomeDxe/MetronomeDxe.inf",
        "  INF ArmPkg/Drivers/TimerDxe/TimerDxe.inf",
        "  INF MdeModulePkg/Universal/ResetSystemRuntimeDxe/ResetSystemRuntimeDxe.inf",
        "  INF MdeModulePkg/Universal/Disk/DiskIoDxe/DiskIoDxe.inf",
        "  INF MdeModulePkg/Universal/Disk/PartitionDxe/PartitionDxe.inf",
        "  INF MdeModulePkg/Universal/Disk/UnicodeCollation/EnglishDxe/EnglishDxe.inf",
        "  INF FatPkg/EnhancedFatDxe/Fat.inf",
        "  INF MdeModulePkg/Universal/Variable/RuntimeDxe/VariableRuntimeDxe.inf",
        "",
        "!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1 && $(HAS_VENDOR_BINARIES) == 1",
    ]
    for mod in [m for m in apriori_vendor if m in CUSTOM_DISPLAY_MODULES]:
        ap_lines.append(f"  INF Binaries/dagu/{mod}/{mod}.inf")
    ap_lines += [
        "!else",
        "  INF SiliciumPkg/Drivers/SimpleFbDxe/SimpleFbDxe.inf",
        "!endif",
        "",
        "!if $(HAS_VENDOR_BINARIES) == 1",
    ]
    for mod in [m for m in apriori_vendor if m not in CUSTOM_DISPLAY_MODULES]:
        ap_lines.append(f"  INF Binaries/dagu/{mod}/{mod}.inf")
    ap_lines += [
        "!endif",
        "",
        "  INF MdeModulePkg/Universal/WatchdogTimerDxe/WatchdogTimer.inf",
        "  INF MdeModulePkg/Universal/SecurityStubDxe/SecurityStubDxe.inf",
        "  INF EmbeddedPkg/EmbeddedMonotonicCounter/EmbeddedMonotonicCounter.inf",
        "  INF EmbeddedPkg/RealTimeClockRuntimeDxe/RealTimeClockRuntimeDxe.inf",
        "  INF MdeModulePkg/Universal/PrintDxe/PrintDxe.inf",
        "  INF MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf",
        "  INF MdeModulePkg/Universal/CapsuleRuntimeDxe/CapsuleRuntimeDxe.inf",
        "  INF MdeModulePkg/Universal/HiiDatabaseDxe/HiiDatabaseDxe.inf",
        "  INF MdeModulePkg/Universal/BdsDxe/BdsDxe.inf",
        "  INF EmbeddedPkg/SimpleTextInOutSerial/SimpleTextInOutSerial.inf",
        "  INF MdeModulePkg/Universal/Console/ConPlatformDxe/ConPlatformDxe.inf",
        "  INF MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitterDxe.inf",
        "  INF MdeModulePkg/Universal/Console/GraphicsConsoleDxe/GraphicsConsoleDxe.inf",
        "}",
    ]
    (inc_dir / "APRIORI.inc").write_text("\n".join(ap_lines) + "\n", encoding="utf-8")

    # 3. RAW.inc (filter out uefiplat.cfg which Mu-Silicium supplies via MemoryMapLib/ConfigurationMapLib)
    filtered_raws = [r for r in raws if Path(r[1]).name.lower() != "uefiplat.cfg"]
    panel_raws = [r for r in filtered_raws if r[1].lower().endswith(".xml")]
    # Keep essential board config / battery provision RAW files (drop large splash BMPs that bloat the 3 MiB FD)
    base_raws = [
        r for r in filtered_raws
        if not r[1].lower().endswith((".xml", ".bmp", ".png", ".jpg", ".fv"))
    ]
    raw_lines = [
        "# Auto-generated by scripts/import-dagu-xbl.py from stock dagu xbl.elf.",
        "!if $(HAS_VENDOR_BINARIES) == 1",
    ]
    if panel_raws:
        raw_lines.append("!if $(USE_CUSTOM_DISPLAY_DRIVER) == 1")
        for guid, ui, rel in panel_raws:
            raw_lines += [
                f"  FILE FREEFORM = {guid} {{",
                f'    SECTION UI = "{ui}"',
                f"    SECTION RAW = {rel}",
                "  }",
                "",
            ]
        raw_lines.append("!endif")
        raw_lines.append("")
    for guid, ui, rel in base_raws:
        raw_lines += [
            f"  FILE FREEFORM = {guid} {{",
            f'    SECTION UI = "{ui}"',
            f"    SECTION RAW = {rel}",
            "  }",
            "",
        ]
    raw_lines.append("!endif")
    (inc_dir / "RAW.inc").write_text("\n".join(raw_lines) + "\n", encoding="utf-8")
    return active_vendor


def main() -> int:
    parser = argparse.ArgumentParser(description="Import stock dagu xbl.elf DXE binaries into uefi-dagu.")
    src_group = parser.add_mutually_exclusive_group(required=True)
    src_group.add_argument("--xbl", help="Path to stock dagu xbl.elf (pure-Python unpack by default)")
    src_group.add_argument("--rom", help="Path to stock dagu fastboot ROM (.tgz or extracted directory)")
    src_group.add_argument("--uefi-dump", help="Path to existing UEFIReader output directory")
    parser.add_argument("--uefi", default="uefi-dagu", help="Path to uefi-dagu checkout (default: uefi-dagu)")
    parser.add_argument("--all-vendor-dxes", action="store_true", help="Include all non-excluded vendor DXEs in DXE.inc")
    parser.add_argument("--update-proprietary-list", action="store_true", help="Record measured xbl.elf SHA-256 in proprietary-files.txt")
    args = parser.parse_args()

    device_root = Path(__file__).resolve().parents[1]
    uefi_root = Path(args.uefi).resolve()
    dagu_pkg = uefi_root / "Platforms/Xiaomi/daguPkg"
    if not dagu_pkg.is_dir():
        raise SystemExit(f"FAIL: daguPkg not found at {dagu_pkg}")

    cache_dir = device_root / ".cache/firmware"
    xbl_sha256 = None

    if args.uefi_dump:
        dump_dir = Path(args.uefi_dump).resolve()
        if not dump_dir.is_dir():
            raise SystemExit(f"FAIL: --uefi-dump directory not found: {dump_dir}")
    else:
        xbl_path = Path(args.xbl).resolve() if args.xbl else extract_xbl_from_rom(Path(args.rom).resolve(), cache_dir)
        if not xbl_path.is_file():
            raise SystemExit(f"FAIL: xbl.elf not found: {xbl_path}")
        xbl_sha256 = sha256_file(xbl_path)
        dump_dir = extract_xbl_pure_python(xbl_path, cache_dir / "xbl-dump")

    mem_ok, mem_mm, cfg_ok, cfg_mm = verify_uefiplat_cfg(dump_dir, dagu_pkg)
    apriori_order = parse_apriori_order(dump_dir)
    modules, raws, hashes = stage_vendor_modules(dump_dir, uefi_root / "Binaries/dagu")
    if not modules:
        raise SystemExit(f"FAIL: no vendor .inf modules found under {dump_dir}")

    active_vendor = write_include_files(dagu_pkg, modules, apriori_order, raws, args.all_vendor_dxes)

    manifest_dir = dagu_pkg / "DaguInputs"
    manifest_dir.mkdir(parents=True, exist_ok=True)
    manifest = {
        "xbl_sha256": xbl_sha256,
        "uefiplat_verify": {
            "memory_map_matched": mem_ok,
            "memory_map_mismatches": mem_mm,
            "config_params_matched": cfg_ok,
            "config_params_mismatches": cfg_mm,
        },
        "staged_modules": len(modules),
        "active_modules": len(active_vendor),
        "active_module_names": active_vendor,
        "raw_files": len(raws),
        "files_sha256": hashes,
    }
    (manifest_dir / "Vendor.manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    if args.update_proprietary_list and xbl_sha256:
        prop_file = device_root / "proprietary-files.txt"
        line = f".cache/firmware/xbl.elf | OS2.0.10.0.ULZCNXM-ota | {xbl_sha256} | uefi-dagu\n"
        existing = prop_file.read_text(encoding="utf-8") if prop_file.is_file() else ""
        if xbl_sha256 not in existing:
            with prop_file.open("a", encoding="utf-8") as f:
                f.write(line)
            print(f"Updated {prop_file} with xbl.elf SHA-256.")

    print(
        f"PASS: staged {len(modules)} modules ({len(active_vendor)} active in DXE.inc) "
        f"and {len(raws)} RawFiles into {uefi_root / 'Binaries/dagu'}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

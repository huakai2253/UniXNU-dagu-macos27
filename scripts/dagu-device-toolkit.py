#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Xiaomi Pad 5 Pro 12.4 (dagu) Post-Unlock Hardware Probe, Firmware Pull,
BT Bundle Packer, and Safe One-Shot Fastboot Boot Toolkit.

Strictly sanctioned official-unlock workflow only:
  - Never flashes or modifies any partition on the device (one-shot `fastboot boot` only).
  - Never contains unlock bypass, EDL, or firehose steps.
  - Keeps all extracted proprietary firmware strictly under git-ignored `.cache/firmware/` or `out/`.

Subcommands:
  probe           Query connected dagu over ADB for exact DRAM size, userdata GPT LBA,
                  touch IC model (HX83121 vs NT36523), and display mode.
  pull-firmware   Pull GPU (a650_*), QCA6390 Wi-Fi/BT, and ADSP firmware from
                  /vendor/firmware_mnt/image, validate headers, compute SHA-256,
                  and append verified entries to proprietary-files.txt.
  pack-bt-bundle  Pack verified htbtfw20.tlv + htnv20.bin into out/dagu-bt-firmware.bin
                  (DAGUBTFW container with FNV-1a integrity checksum for DaguWirelessService).
  safe-boot       Verify out/uefi/Mu-dagu-DEBUG.img and run one-shot `fastboot boot`
                  (refuses any partition flash).
  self-test       Run offline verification of validators and real BT bundle packing.
"""
import argparse
import hashlib
import json
import re
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PLAT_TOOLS = ROOT / ".cache/platform-tools"
ADB = PLAT_TOOLS / ("adb.exe" if sys.platform == "win32" else "adb")
FASTBOOT = PLAT_TOOLS / ("fastboot.exe" if sys.platform == "win32" else "fastboot")
BT_SUBSYS_DIR = ROOT / ".cache/firmware/subsys/bt"
PULLED_FW_DIR = ROOT / ".cache/firmware/device-pulled"
PROP_FILE = ROOT / "proprietary-files.txt"
OUT_BT_BUNDLE = ROOT / "out/dagu-bt-firmware.bin"
OUT_UEFI_IMG = ROOT / "out/uefi/Mu-dagu-DEBUG.img"

DAGU_BT_BUNDLE_MAGIC = b"DAGUBTFW"
DAGU_BT_BUNDLE_VERSION = 1

REQUIRED_DEVICE_FW = [
    ("a650_gmu.bin", "adreno650-gmu"),
    ("a650_sqe.fw", "adreno650-sqe"),
    ("a650_zap.mdt", "adreno650-zap-mdt"),
    ("a650_zap.b00", "adreno650-zap-seg"),
    ("a650_zap.b01", "adreno650-zap-seg"),
    ("a650_zap.b02", "adreno650-zap-seg"),
    ("amss.bin", "qca6390-wifi-amss"),
    ("m3.bin", "qca6390-wifi-m3"),
    ("board-2.bin", "qca6390-wifi-board2"),
    ("adsp.mdt", "sm8250-adsp-mdt"),
]


def fnv1a_32(data: bytes) -> int:
    h = 0x811C9DC5
    for b in data:
        h ^= b
        h = (h * 0x01000193) & 0xFFFFFFFF
    return h


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def validate_firmware_header(name: str, data: bytes) -> tuple[bool, str]:
    if len(data) < 16:
        return False, f"too small ({len(data)} B)"
    if name.endswith(".mdt") or name in ("amss.bin", "m3.bin"):
        if data[:4] == b"\x7fELF":
            return True, f"ELF OK ({len(data)} B)"
        if name in ("amss.bin", "m3.bin") and len(data) >= 4096:
            return True, f"MHI binary ({len(data)} B)"
        return False, f"unexpected header {data[:4].hex()}"
    if name == "a650_sqe.fw":
        ver = struct.unpack_from("<I", data, 0)[0]
        ok = 0x4000 <= len(data) <= 0x20000 and ver not in (0, 0xFFFFFFFF)
        return ok, f"SQE ver=0x{ver:08x} ({len(data)} B)"
    if name == "a650_gmu.bin":
        ok = 0x1000 <= len(data) <= 0x100000 and (len(data) & 3) == 0
        return ok, f"GMU fw ({len(data)} B)"
    if name == "board-2.bin":
        ok = data.startswith(b"QCA-ATH11K-BOARD")
        return ok, f"ATH11K board-2 ({len(data)} B)"
    if name.endswith(".tlv") or name == "htnv20.bin":
        tlv_len = data[1] | (data[2] << 8) | (data[3] << 16)
        ok = (tlv_len + 4) == len(data)
        return ok, f"QCA TLV type=0x{data[0]:02x} len={tlv_len}+4=={len(data)}"
    return True, f"raw segment ({len(data)} B)"


def pack_bt_bundle(rampatch_path: Path, nvm_path: Path, out_path: Path) -> dict:
    rp = rampatch_path.read_bytes()
    nv = nvm_path.read_bytes()
    ok_rp, msg_rp = validate_firmware_header(rampatch_path.name, rp)
    ok_nv, msg_nv = validate_firmware_header(nvm_path.name, nv)
    if not ok_rp:
        raise SystemExit(f"Invalid rampatch {rampatch_path}: {msg_rp}")
    if not ok_nv:
        raise SystemExit(f"Invalid NVM {nvm_path}: {msg_nv}")

    payload = rp + nv
    checksum = fnv1a_32(payload)
    # 24-byte header: 8B magic, u32 version, u32 rp_len, u32 nv_len, u32 fnv1a_32
    header = struct.pack("<8sIIII", DAGU_BT_BUNDLE_MAGIC, DAGU_BT_BUNDLE_VERSION, len(rp), len(nv), checksum)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(header + payload)
    return {
        "bundle": str(out_path),
        "bytes": len(header) + len(payload),
        "rampatch_bytes": len(rp),
        "nvm_bytes": len(nv),
        "fnv1a_32": f"0x{checksum:08x}",
        "sha256": sha256_file(out_path),
    }


def unpack_and_verify_bt_bundle(bundle_path: Path) -> tuple[bytes, bytes]:
    raw = bundle_path.read_bytes()
    if len(raw) < 24:
        raise ValueError("bundle too short")
    magic, ver, rp_len, nv_len, expect_crc = struct.unpack_from("<8sIIII", raw, 0)
    if magic != DAGU_BT_BUNDLE_MAGIC or ver != DAGU_BT_BUNDLE_VERSION:
        raise ValueError("bad DAGUBTFW magic/version")
    if 24 + rp_len + nv_len != len(raw):
        raise ValueError("bundle length mismatch")
    payload = raw[24:]
    if fnv1a_32(payload) != expect_crc:
        raise ValueError("bundle FNV-1a checksum mismatch")
    return payload[:rp_len], payload[rp_len:]


def run_adb(args: list[str]) -> str:
    exe = str(ADB) if ADB.is_file() else "adb"
    res = subprocess.run([exe, *args], capture_output=True, text=True, timeout=30)
    if res.returncode != 0:
        raise SystemExit(f"adb {' '.join(args)} failed: {(res.stderr or res.stdout).strip()}")
    return res.stdout


def sysfs_512b_to_lba(start_512: int, size_512: int, lba_bytes: int) -> tuple[int, int]:
    """Linux /sys/block/*/start & size are always in 512-byte sectors; convert to logical LBA."""
    if lba_bytes <= 0 or (lba_bytes % 512) != 0:
        raise ValueError(f"invalid lba_bytes={lba_bytes}")
    scale = lba_bytes // 512
    if (start_512 % scale) != 0 or (size_512 % scale) != 0:
        raise ValueError(f"partition sectors ({start_512}, {size_512}) not aligned to {lba_bytes}B LBA")
    first_lba = start_512 // scale
    count_lba = size_512 // scale
    last_lba = (first_lba + count_lba - 1) if count_lba > 0 else 0
    return first_lba, last_lba


def cmd_probe(_args: argparse.Namespace) -> None:
    model = run_adb(["shell", "getprop", "ro.product.device"]).strip()
    inc = run_adb(["shell", "getprop", "ro.build.version.incremental"]).strip()
    meminfo = run_adb(["shell", "cat", "/proc/meminfo"])
    m_mem = re.search(r"MemTotal:\s+(\d+)\s+kB", meminfo)
    mem_kb = int(m_mem.group(1)) if m_mem else 0
    if mem_kb <= 0:
        dram_gib = None
        dram_hex = "TODO(unmeasured)"
    else:
        dram_gib = 12 if mem_kb > 9_000_000 else (8 if mem_kb > 6_500_000 else 6)
        dram_hex = hex(dram_gib * 1024 * 1024 * 1024)

    ud_dev = run_adb(["shell", "readlink", "-f", "/dev/block/by-name/userdata"]).strip()
    ud_part = Path(ud_dev).name if ud_dev.startswith("/dev/block/") else "sda34"
    ud_disk = re.sub(r"\d+$", "", ud_part) or "sda"
    sda_start = run_adb(["shell", "cat", f"/sys/block/{ud_disk}/{ud_part}/start"]).strip()
    sda_size = run_adb(["shell", "cat", f"/sys/block/{ud_disk}/{ud_part}/size"]).strip()
    lba_bytes_str = run_adb(["shell", "cat", f"/sys/block/{ud_disk}/queue/logical_block_size"]).strip()
    lba_bytes = int(lba_bytes_str) if lba_bytes_str.isdigit() else 4096
    touch_nodes = run_adb(["shell", "ls", "/sys/bus/spi/drivers/", "/proc/touchpanel/", "2>/dev/null || true"]).strip()
    disp_mode = run_adb(["shell", "wm", "size"]).strip()

    start_512 = int(sda_start) if sda_start.isdigit() else 0
    size_512 = int(sda_size) if sda_size.isdigit() else 0
    first_lba, last_lba = sysfs_512b_to_lba(start_512, size_512, lba_bytes) if (start_512 and size_512) else (0, 0)
    report = {
        "device": model,
        "build": inc,
        "mem_total_kb": mem_kb,
        "dram_gib_sku": dram_gib,
        "dram_size_hex": dram_hex,
        "userdata_first_lba": hex(first_lba),
        "userdata_last_lba": hex(last_lba),
        "lba_bytes": lba_bytes,
        "display_wm_size": disp_mode,
        "touch_drivers": touch_nodes,
    }
    out_json = ROOT / "out/dagu-device-probe.json"
    out_json.parent.mkdir(parents=True, exist_ok=True)
    out_json.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report, indent=2))
    print(f"\nSaved probe report to {out_json}")


def cmd_pull_firmware(args: argparse.Namespace) -> None:
    PULLED_FW_DIR.mkdir(parents=True, exist_ok=True)
    overlay_fw_dir = ROOT / "out/dagu-rootfs-overlay/Library/Firmware/dagu"
    overlay_fw_dir.mkdir(parents=True, exist_ok=True)
    existing = PROP_FILE.read_text(encoding="utf-8") if PROP_FILE.is_file() else ""
    new_lines: list[str] = []
    pulled_ok = 0
    for fname, consumer in REQUIRED_DEVICE_FW:
        dst = PULLED_FW_DIR / fname
        remote = f"{args.remote_dir.rstrip('/')}/{fname}"
        try:
            run_adb(["pull", remote, str(dst)])
        except SystemExit as exc:
            print(f"[SKIP] {fname}: {exc}")
            continue
        data = dst.read_bytes()
        ok, info = validate_firmware_header(fname, data)
        digest = sha256_file(dst)
        print(f"[{'PASS' if ok else 'WARN'}] {fname:16s} {info:36s} sha256={digest[:16]}...")
        rel = f".cache/firmware/device-pulled/{fname}"
        if ok:
            (overlay_fw_dir / fname).write_bytes(data)
            pulled_ok += 1
        else:
            dst.unlink(missing_ok=True)
        if ok and rel not in existing:
            new_lines.append(f"{rel} | on-device({remote}) | {digest} | {consumer}")
    if new_lines:
        with PROP_FILE.open("a", encoding="utf-8") as f:
            for ln in new_lines:
                f.write(ln + "\n")
        print(f"Appended {len(new_lines)} verified hashes to {PROP_FILE}")
    if pulled_ok == 0:
        raise SystemExit(
            f"pull-firmware failed: 0/{len(REQUIRED_DEVICE_FW)} validated blobs pulled from {args.remote_dir} "
            "(ensure device is connected via ADB with read access to vendor firmware)."
        )
    print(f"Synced {pulled_ok}/{len(REQUIRED_DEVICE_FW)} validated blobs to {overlay_fw_dir}")


def cmd_pack_bt_bundle(args: argparse.Namespace) -> None:
    rp = Path(args.rampatch)
    nv = Path(args.nvm)
    out = Path(args.output)
    info = pack_bt_bundle(rp, nv, out)
    print(json.dumps(info, indent=2))


def cmd_safe_boot(args: argparse.Namespace) -> None:
    img = Path(args.image)
    if not img.is_file():
        raise SystemExit(f"Boot image not found: {img}")
    raw = img.read_bytes()
    if not raw.startswith(b"ANDROID!"):
        raise SystemExit(f"Refusing non-Android boot image: {img}")
    digest = sha256_file(img)
    print(f"Verified boot image: {img} ({len(raw)} B, sha256={digest})")
    exe = str(FASTBOOT) if FASTBOOT.is_file() else "fastboot"
    if args.dry_run:
        print(f"[DRY-RUN] Would verify `fastboot getvar product == dagu` and execute one-shot memory boot (NO flash): {exe} boot {img}")
        return
    prod_res = subprocess.run([exe, "getvar", "product"], capture_output=True, text=True, timeout=15)
    prod_out = (prod_res.stdout + "\n" + prod_res.stderr).strip()
    if prod_res.returncode != 0 or not re.search(r"product:\s*dagu\b", prod_out, re.I):
        raise SystemExit(f"Refusing fastboot boot: connected device is not 'dagu' (got: {prod_out!r})")
    subprocess.run([exe, "boot", str(img)], check=True)


def cmd_self_test(_args: argparse.Namespace) -> None:
    rp = BT_SUBSYS_DIR / "htbtfw20.tlv"
    nv = BT_SUBSYS_DIR / "htnv20.bin"
    if not (rp.is_file() and nv.is_file()):
        raise SystemExit(f"missing extracted BT firmware in {BT_SUBSYS_DIR}")
    info = pack_bt_bundle(rp, nv, OUT_BT_BUNDLE)
    rp2, nv2 = unpack_and_verify_bt_bundle(OUT_BT_BUNDLE)
    if rp2 != rp.read_bytes() or nv2 != nv.read_bytes():
        raise SystemExit("BT bundle round-trip mismatch")
    if not validate_firmware_header("a650_zap.mdt", b"\x7fELF" + b"\x00" * 60)[0]:
        raise SystemExit("a650_zap.mdt header validator failed")
    if not validate_firmware_header("board-2.bin", b"QCA-ATH11K-BOARD" + b"\x00" * 64)[0]:
        raise SystemExit("board-2.bin header validator failed")
    if not validate_firmware_header("a650_sqe.fw", struct.pack("<I", 0x01050650) + b"\x00" * 0x4000)[0]:
        raise SystemExit("a650_sqe.fw header validator failed")
    # Verify 512B sysfs -> 4096B UFS LBA conversion (0x290000 * 8 = 21495808)
    f_lba, l_lba = sysfs_512b_to_lba(0x290000 * 8, 1024 * 8, 4096)
    if f_lba != 0x290000 or l_lba != 0x2903FF:
        raise SystemExit(f"LBA conversion bug: {hex(f_lba)}..{hex(l_lba)}")
    print(f"PASS: dagu-device-toolkit self-test (real BT bundle {info['bytes']} B, fnv1a={info['fnv1a_32']}, sha256={info['sha256'][:16]}...)")


def main() -> None:
    ap = argparse.ArgumentParser(description="Xiaomi Pad 5 Pro 12.4 (dagu) device bring-up toolkit")
    sub = ap.add_subparsers(dest="cmd", required=True)
    sub.add_parser("probe", help="Probe connected dagu via ADB for exact hardware geometry")
    p_pull = sub.add_parser("pull-firmware", help="Pull and verify GPU/Wi-Fi/ADSP firmware via ADB")
    p_pull.add_argument("--remote-dir", default="/vendor/firmware_mnt/image")
    p_bt = sub.add_parser("pack-bt-bundle", help="Pack htbtfw20.tlv + htnv20.bin into DAGUBTFW bundle")
    p_bt.add_argument("--rampatch", default=str(BT_SUBSYS_DIR / "htbtfw20.tlv"))
    p_bt.add_argument("--nvm", default=str(BT_SUBSYS_DIR / "htnv20.bin"))
    p_bt.add_argument("--output", default=str(OUT_BT_BUNDLE))
    p_boot = sub.add_parser("safe-boot", help="One-shot `fastboot boot` (never flashes partitions)")
    p_boot.add_argument("--image", default=str(OUT_UEFI_IMG))
    p_boot.add_argument("--dry-run", action="store_true")
    sub.add_parser("self-test", help="Run offline toolkit self-test and build out/dagu-bt-firmware.bin")

    args = ap.parse_args()
    {
        "probe": cmd_probe,
        "pull-firmware": cmd_pull_firmware,
        "pack-bt-bundle": cmd_pack_bt_bundle,
        "safe-boot": cmd_safe_boot,
        "self-test": cmd_self_test,
    }[args.cmd](args)


if __name__ == "__main__":
    main()

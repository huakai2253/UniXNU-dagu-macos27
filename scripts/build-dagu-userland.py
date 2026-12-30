#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Stage 2 macOS 27.3 Userland Daemon Builder, Rootfs Overlay Stager & NGPUADD2 Packager
for Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC).

Produces:
  1. out/dagu-rootfs-overlay/
       - Library/LaunchDaemons/org.dagu.firmware-loader.plist
       - Library/LaunchDaemons/org.dagu.thermald.plist
       - Library/Firmware/dagu/dagu-bt-firmware.bin (real extracted QCA6390 BT bundle)
       - Library/Firmware/dagu/<any pulled GPU/Wi-Fi/ADSP blobs from .cache/firmware/device-pulled/>
       - Library/Firmware/dagu/firmware-manifest.json (complete SHA-256 & readiness inventory)
       - Library/PrivilegedHelperTools/{dagu-firmware-loader,dagu-thermald} (in --mode macos-arm64e)
  2. out/dagu-userland.ngpuadd2 (NGPUADD2 container verified by lossless extract_ngpuadd2 round-trip)
  3. Verifies APFS Data seed overlay merging (`make-macos-data-seed-linux.py:build_fs_tree`)
  4. In `--mode host`: builds ASan/UBSan test binaries of both daemons and runs end-to-end self-tests.
     In `--mode macos-arm64e`: builds arm64e Mach-O daemons, 4 KiB-signs via codesign-adhoc.py,
     and writes `out/dagu-userland-trust.json` with CDHashes for TrustCache #4.
"""
from __future__ import annotations

import argparse
import hashlib
import importlib.util
import json
import os
import plistlib
import re
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
DRV_DIR = ROOT / "scripts/dagu-drivers"
USR_DIR = ROOT / "scripts/dagu-userland"
SIGNER = ROOT / "scripts/codesign-adhoc.py"
PULLED_FW_DIR = ROOT / ".cache/firmware/device-pulled"
REAL_BT_BUNDLE = ROOT / "out/dagu-bt-firmware.bin"

EXPECTED_FIRMWARE = [
    ("dagu-bt-firmware.bin", "qca6390-bt-bundle", True),
    ("a650_gmu.bin",         "adreno650-gmu",     True),
    ("a650_sqe.fw",          "adreno650-sqe",     True),
    ("a650_zap.mdt",         "adreno650-zap-mdt", True),
    ("a650_zap.b00",         "adreno650-zap-seg", False),
    ("a650_zap.b01",         "adreno650-zap-seg", False),
    ("a650_zap.b02",         "adreno650-zap-seg", False),
    ("amss.bin",             "qca6390-wifi-amss", False),
    ("m3.bin",               "qca6390-wifi-m3",   False),
    ("board-2.bin",          "qca6390-wifi-board2", False),
    ("adsp.mdt",             "sm8250-adsp-mdt",   False),
]

DAEMONS = [
    ("dagu-firmware-loader", USR_DIR / "firmware-loader/dagu-firmware-loader.c",
     USR_DIR / "firmware-loader/org.dagu.firmware-loader.plist", "org.dagu.firmware-loader"),
    ("dagu-thermald",        USR_DIR / "thermald/dagu-thermald.c",
     USR_DIR / "thermald/org.dagu.thermald.plist",               "org.dagu.thermald"),
    ("dagu-boot-healthy",    USR_DIR / "boot-healthy/dagu-boot-healthy.c",
     USR_DIR / "boot-healthy/org.dagu.boot-healthy.plist",       "org.dagu.boot-healthy"),
]

# macOS 27 system launchd jobs that crash/respawn-loop or panic on non-Apple Qualcomm hardware
# (verified against yzddmr6/onepluspad-2pro-macos image/disabled-jobs):
#   - watchdogd: exits without Apple IOWatchdog -> kernel panic
#   - mobileactivationd: crashes without factory UIK/UCRT -> blocks App Store / lskdd
#   - prngseedd: exits without Apple SEP (113 respawns/25m)
#   - xprotectd & endpointsecurityd: exits without EndpointSecurity kext (186 respawns/25m)
#   - modelcatalogd: tries downloading multi-GB Apple Intelligence ANE models
DAGU_DISABLED_SYSTEM_JOBS = (
    "com.apple.watchdogd",
    "com.apple.mobileactivationd",
    "com.apple.prngseedd",
    "com.apple.security.xprotectd",
    "com.apple.endpointsecurity.endpointsecurityd",
    "com.apple.modelcatalogd",
)

# Additional heavy background macOS 27 jobs that assume Apple ANE / 16+ GB RAM and consume
# 1.2-2.0 GB RAM + sustained UFS I/O on Snapdragon 870 (8+256) without hardware ANE support.
DAGU_8GB_PERF_DISABLED_JOBS = (
    "com.apple.photoanalysisd",
    "com.apple.mediaanalysisd",
    "com.apple.assistantd",
    "com.apple.siriactionsd",
    "com.apple.triald",
    "com.apple.biomesyncd",
    "com.apple.duetexpertd",
    "com.apple.intelligenceplatformd",
)

# Spotlight indexers: disabled by default on 8 GB / single-queue UFS bring-up to eliminate
# background I/O storms (re-enable via --keep-spotlight).
DAGU_SPOTLIGHT_JOBS = (
    "com.apple.metadata.mds",
    "com.apple.metadata.mds.scan",
    "com.apple.metadata.mds.index",
)


def load_module(name: str, path: Path):
    spec = importlib.util.spec_from_file_location(name, path)
    if spec is None or spec.loader is None:
        raise RuntimeError(f"Cannot load module {path}")
    mod = importlib.util.module_from_spec(spec)
    sys.modules[name] = mod
    spec.loader.exec_module(mod)
    return mod


def sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def parse_cdhash(output: str) -> str:
    m = re.search(r"^CDHash=([0-9a-f]{40})$", output, re.M)
    if not m:
        raise SystemExit(f"Failed to parse CDHash from signer:\n{output}")
    if not re.search(r"^Page size=4096$", output, re.M):
        raise SystemExit(f"Signer did not emit 4096-byte page size:\n{output}")
    return m.group(1)


def stage_overlay(
    overlay_dir: Path,
    bt_bundle: Path,
    pulled_dir: Path,
    toolkit_mod,
    *,
    keep_spotlight: bool = False,
    keep_transparency: bool = False,
) -> dict:
    if overlay_dir.exists():
        shutil.rmtree(overlay_dir)
    ld_dir = overlay_dir / "Library/LaunchDaemons"
    fw_dir = overlay_dir / "Library/Firmware/dagu"
    helper_dir = overlay_dir / "Library/PrivilegedHelperTools"
    pref_dir = overlay_dir / "Library/Preferences"
    xpc_dir = overlay_dir / "private/var/db/com.apple.xpc.launchd"
    for d in (ld_dir, fw_dir, helper_dir, pref_dir, xpc_dir):
        d.mkdir(parents=True, exist_ok=True)

    # 1. Stage & validate LaunchDaemons plists
    staged_plists = []
    for _bin_name, _src, plist_src, expected_label in DAEMONS:
        raw = plist_src.read_bytes()
        obj = plistlib.loads(raw)
        if obj.get("Label") != expected_label:
            raise SystemExit(f"{plist_src}: Label={obj.get('Label')} != {expected_label}")
        dst = ld_dir / plist_src.name
        dst.write_bytes(raw)
        staged_plists.append(dst.relative_to(overlay_dir).as_posix())

    # 1a. Persistent Turnip/Mesa IR3 shader disk cache + Metal validation off (uses built-in /bin/sh
    # and /bin/launchctl so it never depends on custom host-built binaries). Eliminates repeated
    # AIR->NIR->IR3 shader recompilation stutter across app restarts on Snapdragon 870.
    gpu_perf_plist = {
        "Label": "org.dagu.gpu-perf-env",
        "ProgramArguments": [
            "/bin/sh",
            "-c",
            "mkdir -p /private/var/cache/dagu-shaders && chmod 1777 /private/var/cache/dagu-shaders && "
            "/bin/launchctl setenv MESA_SHADER_CACHE_DISABLE false && "
            "/bin/launchctl setenv MESA_SHADER_CACHE_MAX_SIZE 512M && "
            "/bin/launchctl setenv MESA_SHADER_CACHE_DIR /private/var/cache/dagu-shaders && "
            "/bin/launchctl setenv MTL_SHADER_VALIDATION 0",
        ],
        "RunAtLoad": True,
        "KeepAlive": False,
    }
    gpu_perf_path = ld_dir / "org.dagu.gpu-perf-env.plist"
    gpu_perf_path.write_bytes(plistlib.dumps(gpu_perf_plist, fmt=plistlib.FMT_XML))
    staged_plists.append(gpu_perf_path.relative_to(overlay_dir).as_posix())

    # 1b. Stage macOS 27 stability & 8 GB RAM performance plists
    disabled_jobs = list(DAGU_DISABLED_SYSTEM_JOBS) + list(DAGU_8GB_PERF_DISABLED_JOBS)
    if not keep_spotlight:
        disabled_jobs += list(DAGU_SPOTLIGHT_JOBS)
    (xpc_dir / "disabled.plist").write_bytes(
        plistlib.dumps(dict.fromkeys(disabled_jobs, True), fmt=plistlib.FMT_BINARY)
    )
    (pref_dir / "com.apple.SoftwareUpdate.plist").write_bytes(
        plistlib.dumps({
            "AutomaticDownload": False,
            "AutomaticallyInstallMacOSUpdates": False,
            "ConfigDataInstall": True,
            "CriticalUpdateInstall": True,
        }, fmt=plistlib.FMT_BINARY)
    )
    # Pre-register Xiaomi Nanosic 803 magnetic keyboard dock as ANSI (40) to avoid Setup Assistant block
    (pref_dir / "com.apple.keyboardtype.plist").write_bytes(
        plistlib.dumps({"keyboardtype": {"163-5593-0": 40}}, fmt=plistlib.FMT_BINARY)
    )
    # Reduce WindowServer Gaussian blur GPU memory bandwidth (~40-60% savings on Adreno 650 44 GB/s bus)
    if not keep_transparency:
        (pref_dir / "com.apple.universalaccess.plist").write_bytes(
            plistlib.dumps({
                "reduceTransparency": True,
                "reduceMotion": False,
            }, fmt=plistlib.FMT_BINARY)
        )
    (pref_dir / "com.apple.WindowServer.plist").write_bytes(
        plistlib.dumps({
            "DisplayResolutionEnabled": True,
        }, fmt=plistlib.FMT_BINARY)
    )

    # 2. Stage real BT bundle + any pulled device firmware blobs
    inventory = []
    ready_count = 0
    for fname, role, core_required in EXPECTED_FIRMWARE:
        src = bt_bundle if fname == "dagu-bt-firmware.bin" else (pulled_dir / fname)
        if src.is_file():
            raw = src.read_bytes()
            if fname == "dagu-bt-firmware.bin":
                toolkit_mod.unpack_and_verify_bt_bundle(src)
                validation = f"DAGUBTFW verified ({len(raw)} B)"
            else:
                ok, info = toolkit_mod.validate_firmware_header(fname, raw)
                if not ok:
                    raise SystemExit(f"Pulled firmware failed validation: {src} ({info})")
                validation = info
            (fw_dir / fname).write_bytes(raw)
            ready_count += 1
            inventory.append({
                "file": fname,
                "role": role,
                "core_required": core_required,
                "status": "ready",
                "bytes": len(raw),
                "sha256": sha256_bytes(raw),
                "validation": validation,
            })
        else:
            inventory.append({
                "file": fname,
                "role": role,
                "core_required": core_required,
                "status": "pending-device-pull",
                "pull_hint": f"python3 scripts/dagu-device-toolkit.py pull-firmware (from /vendor/firmware_mnt/image/{fname})",
            })

    manifest = {
        "device": "dagu",
        "model": "Xiaomi Pad 5 Pro 12.4 (22081281AC)",
        "soc": "SM8250-AC",
        "os_profile": "macos-27.3.1-26C91",
        "launch_daemons": staged_plists,
        "firmware_ready": ready_count,
        "firmware_total": len(EXPECTED_FIRMWARE),
        "firmware": inventory,
    }
    (fw_dir / "firmware-manifest.json").write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    return manifest


def build_and_test_host(host_bin_dir: Path, overlay_dir: Path) -> dict:
    cc = shutil.which("clang") or shutil.which("gcc")
    if not cc:
        raise SystemExit("No clang/gcc found on PATH for --mode host")
    host_bin_dir.mkdir(parents=True, exist_ok=True)
    built = {}
    for bin_name, src, _plist, _label in DAEMONS:
        exe = host_bin_dir / bin_name
        cmd = [
            cc, "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
            "-I", str(DRV_DIR), str(src), "-o", str(exe),
        ]
        subprocess.run(cmd, check=True)
        built[bin_name] = str(exe)

    # Run firmware-loader against staged overlay (including real BT bundle) + synthetic GPU bundle
    with tempfile.TemporaryDirectory() as td:
        tdir = Path(td)
        sqe = bytearray(16384); sqe[0:4] = b"\x50\x06\x05\x01"
        gmu = bytearray(16384); gmu[0:4] = b"\x01\x00\x00\x00"
        zap = bytearray(128);   zap[0:4] = b"\x7fELF"
        (tdir / "a650_sqe.fw").write_bytes(sqe)
        (tdir / "a650_gmu.bin").write_bytes(gmu)
        (tdir / "a650_zap.mdt").write_bytes(zap)
        staged_bt = overlay_dir / "Library/Firmware/dagu/dagu-bt-firmware.bin"
        fw_args = [built["dagu-firmware-loader"], "--dir", str(tdir), "--validate-only"]
        if staged_bt.is_file():
            fw_args += ["--bt", str(staged_bt)]
        subprocess.run(fw_args, check=True)

        # Run thermald --self-test AND --temp-file --once trajectory check
        subprocess.run([built["dagu-thermald"], "--self-test"], check=True)
        subprocess.run([built["dagu-boot-healthy"], "--self-test"], check=True)
        tf = tdir / "tsens_mc.txt"
        tf.write_text("88000\n", encoding="utf-8")
        r = subprocess.run([built["dagu-thermald"], "--temp-file", str(tf), "--once"],
                           capture_output=True, text=True, check=True)
        if "pressure=3" not in r.stdout:
            raise SystemExit(f"dagu-thermald --temp-file 88000 expected pressure=3, got: {r.stdout}")
    return built


def build_macos_arm64e(overlay_dir: Path, cross_clang: Path | None, sdk: Path | None, trust_out: Path) -> dict:
    helper_dir = overlay_dir / "Library/PrivilegedHelperTools"
    helper_dir.mkdir(parents=True, exist_ok=True)
    if cross_clang and cross_clang.is_file():
        cc = [str(cross_clang)]
    elif sys.platform == "darwin":
        cc = ["xcrun", "clang", "-arch", "arm64e", "-mmacosx-version-min=15.0"]
    else:
        raise SystemExit("macOS arm64e build requires --cross-clang (arm64e-macos27-clang) or a macOS host")

    cdhashes = {}
    for bin_name, src, _plist, ident in DAEMONS:
        exe = helper_dir / bin_name
        cmd = [
            *cc, "-O2", "-std=c11", "-Wall", "-Wextra", "-Werror",
            "-I", str(DRV_DIR), str(src),
            "-framework", "IOKit", "-framework", "CoreFoundation",
            "-Wl,-fixup_chains", "-o", str(exe),
        ]
        if sdk and sdk.is_dir():
            cmd += ["-isysroot", str(sdk)]
        subprocess.run(cmd, check=True)
        os.chmod(exe, 0o755)
        hdr = exe.read_bytes()[:16]
        magic, cputype, subtype = struct.unpack_from("<III", hdr, 0)
        if (magic, cputype, subtype & 0xFFFFFF) != (0xFEEDFACF, 0x0100000C, 2):
            raise SystemExit(f"{exe} is not arm64e Mach-O ({magic:#x}, {cputype:#x}, {subtype:#x})")
        # Mandatory Tier 1 offline SW-PAC rewrite for SM8250-AC (ARMv8.2-A without FEAT_PAuth)
        rewriter = ROOT / "scripts/rewrite-arm64e-pac.py"
        rewritten = exe.with_suffix(".swpac")
        subprocess.run(
            [sys.executable, str(rewriter), str(exe), "--output", str(rewritten), "--verify", "--stats"],
            check=True,
        )
        rewritten.replace(exe)
        os.chmod(exe, 0o755)
        if sys.platform == "darwin" and not (cross_clang and cross_clang.is_file()):
            subprocess.run(
                ["codesign", "--force", "--sign", "-", "--pagesize", "4096", "--identifier", ident, str(exe)],
                check=True,
            )
            subprocess.run(["codesign", "--verify", "--strict", str(exe)], check=True)
            detail = subprocess.run(
                ["codesign", "--display", "--verbose=4", str(exe)],
                check=True, capture_output=True, text=True,
            ).stderr
            m = re.search(r"^CDHash=([0-9a-f]{40})$", detail, re.M)
            if not m:
                raise SystemExit(f"Failed to parse CDHash from codesign output for {exe}:\n{detail}")
            cdh = m.group(1)
        else:
            sig_out = subprocess.check_output(
                [sys.executable, str(SIGNER), "--identifier", ident, str(exe)], text=True
            )
            cdh = parse_cdhash(sig_out)
            subprocess.run([sys.executable, str(SIGNER), "--verify", str(exe)], check=True, stdout=subprocess.DEVNULL)
        cdhashes[bin_name] = {"identifier": ident, "cdhash": cdh, "bytes": exe.stat().st_size}

    trust_out.write_text(json.dumps(cdhashes, indent=2) + "\n", encoding="utf-8")
    return cdhashes


def pack_and_verify_overlay_addon(
    overlay_dir: Path,
    addon_out: Path,
    metal_mod,
    seed_mod,
    *,
    mode: str = "host",
    merge_addon: Path | None = None,
) -> dict:
    # 1. Verify APFS Data seed overlay merge (make-macos-data-seed-linux.py:build_fs_tree)
    _root, _priv, all_nodes, _next_ino = seed_mod.build_fs_tree(skip_setup=True, overlay_dir=overlay_dir)
    by_name = {n.name: n for n in all_nodes}
    for must_have in (
        "org.dagu.firmware-loader.plist",
        "org.dagu.thermald.plist",
        "org.dagu.boot-healthy.plist",
        "org.dagu.gpu-perf-env.plist",
        "firmware-manifest.json",
        "disabled.plist",
        "com.apple.SoftwareUpdate.plist",
        "com.apple.keyboardtype.plist",
        "com.apple.WindowServer.plist",
    ):
        if must_have not in by_name:
            raise SystemExit(f"APFS Data seed tree missing overlay file: {must_have}")

    # In macos-arm64e mode, every LaunchDaemon binary MUST be built & signed before packing.
    # In host mode, skip orphan LaunchDaemons plists from the packed NGPUADD2 so a host-built
    # test artifact can never trigger launchd respawn loops if mistakenly deployed on macOS.
    plist_to_bin = {f"Library/LaunchDaemons/{plist.name}": bin_name for bin_name, _src, plist, _lbl in DAEMONS}
    if mode == "macos-arm64e":
        missing_bins = [
            b for b, _s, _p, _l in DAEMONS
            if not (overlay_dir / "Library/PrivilegedHelperTools" / b).is_file()
        ]
        if missing_bins:
            raise SystemExit(f"Refusing macos-arm64e pack with missing daemon binaries: {missing_bins}")

    # 2. Pack NGPUADD2 container (optionally merging with an existing Metal .gpuaddon) and verify round-trip
    entries_by_rel: dict[str, tuple[int, bytes]] = {}
    if merge_addon is not None and merge_addon.is_file():
        for rel, fmode, body in metal_mod.extract_ngpuadd2(merge_addon):
            entries_by_rel[rel] = (fmode, body)

    skipped_plists: list[str] = []
    for path in sorted(p for p in overlay_dir.rglob("*") if p.is_file()):
        rel = path.relative_to(overlay_dir).as_posix()
        if rel in plist_to_bin:
            bin_rel = overlay_dir / "Library/PrivilegedHelperTools" / plist_to_bin[rel]
            if not bin_rel.is_file():
                skipped_plists.append(rel)
                continue
        is_exec = bool(path.stat().st_mode & 0o111) or rel.startswith(
            ("Library/PrivilegedHelperTools/", "usr/local/bin/", "usr/local/libexec/")
        )
        entries_by_rel[rel] = (0o755 if is_exec else 0o644, path.read_bytes())

    entries: list[tuple[str, int, bytes]] = [(rel, fm, data) for rel, (fm, data) in sorted(entries_by_rel.items())]
    blob = metal_mod.pack_ngpuadd2(entries)
    addon_out.parent.mkdir(parents=True, exist_ok=True)
    addon_out.write_bytes(blob)
    unpacked = metal_mod.extract_ngpuadd2(addon_out)
    if unpacked != entries:
        raise SystemExit("NGPUADD2 round-trip verification failed for dagu userland overlay!")
    return {
        "addon": str(addon_out),
        "deployable": mode == "macos-arm64e",
        "files": len(entries),
        "skipped_orphan_plists": skipped_plists,
        "bytes": len(blob),
        "sha256": sha256_bytes(blob),
        "apfs_tree_nodes": len(all_nodes),
    }


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--mode", choices=("host", "macos-arm64e"), default="host")
    ap.add_argument("--overlay-dir", type=Path, default=ROOT / "out/dagu-rootfs-overlay")
    ap.add_argument("--host-bin-dir", type=Path, default=ROOT / "out/dagu-userland-host")
    ap.add_argument("--addon-out", type=Path, default=ROOT / "out/dagu-userland.ngpuadd2")
    ap.add_argument("--trust-out", type=Path, default=ROOT / "out/dagu-userland-trust.json")
    ap.add_argument("--bt-bundle", type=Path, default=REAL_BT_BUNDLE)
    ap.add_argument("--pulled-dir", type=Path, default=PULLED_FW_DIR)
    ap.add_argument("--cross-clang", type=Path, default=None)
    ap.add_argument("--sdk", type=Path, default=None)
    ap.add_argument("--merge-addon", type=Path, default=None, help="Optional existing Metal NGPUADD2 addon to merge into")
    ap.add_argument("--merge-trustcache", type=Path, default=None, help="Optional existing TrustCache bundle to append daemon CDHashes into")
    ap.add_argument("--keep-spotlight", action="store_true", help="Keep Spotlight mds indexers enabled (disabled by default for 8 GB RAM / UFS I/O)")
    ap.add_argument("--keep-transparency", action="store_true", help="Keep macOS full glass transparency (reduced by default for Adreno 650 bandwidth)")
    args = ap.parse_args()

    toolkit_mod = load_module("dagu_device_toolkit", ROOT / "scripts/dagu-device-toolkit.py")
    metal_mod = load_module("build_macos27_metal_addon", ROOT / "scripts/build-macos27-metal-addon.py")
    seed_mod = load_module("make_macos_data_seed_linux", ROOT / "scripts/make-macos-data-seed-linux.py")

    if args.merge_addon is not None and not args.merge_addon.is_file():
        raise SystemExit(f"Missing --merge-addon file: {args.merge_addon}")
    if args.merge_trustcache is not None and not args.merge_trustcache.is_file():
        raise SystemExit(f"Missing --merge-trustcache file: {args.merge_trustcache}")

    manifest = stage_overlay(
        args.overlay_dir,
        args.bt_bundle,
        args.pulled_dir,
        toolkit_mod,
        keep_spotlight=args.keep_spotlight,
        keep_transparency=args.keep_transparency,
    )
    if args.mode == "host":
        build_info = build_and_test_host(args.host_bin_dir, args.overlay_dir)
    else:
        build_info = build_macos_arm64e(args.overlay_dir, args.cross_clang, args.sdk, args.trust_out)
        if args.merge_trustcache is not None:
            extra_cdhashes = [v["cdhash"] for v in build_info.values() if isinstance(v, dict) and v.get("cdhash")]
            if extra_cdhashes:
                tmp_tc = args.merge_trustcache.with_name(args.merge_trustcache.name + ".tmp")
                metal_mod.build_trustcache(args.merge_trustcache, extra_cdhashes, tmp_tc)
                tmp_tc.replace(args.merge_trustcache)

    pack_info = pack_and_verify_overlay_addon(
        args.overlay_dir, args.addon_out, metal_mod, seed_mod,
        mode=args.mode, merge_addon=args.merge_addon,
    )
    print(json.dumps({
        "mode": args.mode,
        "overlay_dir": str(args.overlay_dir),
        "firmware_ready": f"{manifest['firmware_ready']}/{manifest['firmware_total']}",
        "build": build_info,
        "package": pack_info,
    }, indent=2))
    print(f"PASS: dagu Stage 2 userland overlay & NGPUADD2 ({pack_info['files']} files, {pack_info['bytes']} B, apfs_nodes={pack_info['apfs_tree_nodes']}, deployable={pack_info['deployable']})")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

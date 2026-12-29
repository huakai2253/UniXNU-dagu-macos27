#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC) complete 9-service board driver archive
(DaguBoardDrivers + DaguGpuProbe + DaguTouchHidService + DaguBacklightService + DaguKeyboardService
+ DaguAudioService + DaguWirelessService + DaguUsbCService + DaguPowerService)
into build/dagu-drivers/libDaguDrivers.a for XNU_EXTRA_LD_ARCHIVES.
"""
import hashlib
import json
import os
import subprocess
from pathlib import Path

ROOT = (
    Path(os.environ["UNIXNU_ROOT"]).expanduser().resolve()
    if os.environ.get("UNIXNU_ROOT")
    else (
        Path.cwd().resolve()
        if ((Path.cwd() / "scripts/kernel_target.py").is_file() or (Path.cwd() / "build/xnu").is_dir() or (Path.cwd() / "unixnu").is_file())
        else Path(__file__).resolve().parents[1]
    )
)
DEVICE = Path(os.environ["UNIXNU_DEVICE"]).expanduser().resolve() if os.environ.get("UNIXNU_DEVICE") else Path(__file__).resolve().parents[1]
SRC_DIR = next(
    (p for p in (ROOT / "scripts/dagu-drivers", DEVICE / "scripts/dagu-drivers") if (p / "DaguBoardDrivers.cpp").is_file()),
    ROOT / "scripts/dagu-drivers",
)
OUT = ROOT / "build/dagu-drivers"
OUT.mkdir(parents=True, exist_ok=True)

record_path = ROOT / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json"
if not record_path.is_file():
    raise SystemExit(f"build-dagu-drivers: missing compile record: {record_path}")
record = json.loads(record_path.read_text(encoding="utf-8").strip().rstrip(","))


def build_cmd(source: Path, obj: Path) -> list[str]:
    args = record["arguments"]
    cmd: list[str] = []
    i = 0
    while i < len(args):
        arg = args[i]
        if arg == record["file"]:
            cmd.append(str(source))
        elif arg in ("-o", "-MF", "-MT", "-MJ"):
            if arg == "-o":
                cmd.extend(["-o", str(obj)])
            i += 1
        elif arg == "-Xclang" and i + 1 < len(args) and args[i + 1].startswith("-W"):
            i += 1
        elif not arg.startswith("-W") and arg not in ("-MD", "-MP"):
            cmd.append(arg)
        i += 1
    cmd.extend([
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-Wno-c99-designator",
        "-Wno-reorder-init-list",
        "-Wno-deprecated-enum-enum-conversion",
        "-Wno-unnecessary-virtual-specifier",
        "-Wno-missing-designated-field-initializers",
        "-Wno-deprecated-declarations",
        "-Wno-tautological-pointer-compare",
        "-Wno-unknown-warning-option",
        "-mgeneral-regs-only",
        "-I", str(SRC_DIR),
        "-I", str(ROOT / ".cache/xnu-work/osfmk"),
    ])
    return cmd


UNITS = [
    "DaguBoardDrivers.cpp",
    "DaguGpuProbe.cpp",
    "DaguTouchHidService.cpp",
    "DaguBacklightService.cpp",
    "DaguKeyboardService.cpp",
    "DaguAudioService.cpp",
    "DaguWirelessService.cpp",
    "DaguUsbCService.cpp",
    "DaguPowerService.cpp",
]

objs: list[Path] = []
for uname in UNITS:
    src = SRC_DIR / uname
    obj = OUT / f"{src.stem}.o"
    if not src.is_file():
        raise SystemExit(f"build-dagu-drivers: missing {src}")
    cmd = build_cmd(src, obj)
    (OUT / f"{src.stem}.compile-command.json").write_text(json.dumps(cmd, indent=2) + "\n", encoding="utf-8")
    res = subprocess.run(cmd, cwd=record["directory"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=180)
    (OUT / f"{src.stem}.compile.log").write_text(res.stdout, encoding="utf-8")
    if res.returncode != 0:
        raise SystemExit(f"build-dagu-drivers: failed compiling {src.name}:\n{res.stdout[-3500:]}")
    objs.append(obj)

archive = OUT / "libDaguDrivers.a"
archive.unlink(missing_ok=True)
for ar in (["xcrun", "ar"], ["ar"]):
    try:
        subprocess.run(ar + ["rcs", str(archive), *[str(o) for o in objs]], check=True, timeout=60)
        break
    except (subprocess.CalledProcessError, FileNotFoundError):
        continue
else:
    raise SystemExit("build-dagu-drivers: no usable ar tool found")

report = {
    "archive": str(archive),
    "archive_sha256": hashlib.sha256(archive.read_bytes()).hexdigest(),
    "objects": {o.name: hashlib.sha256(o.read_bytes()).hexdigest() for o in objs},
    "subsystems": [
        "sm8250-clocks", "adreno650-metal", "sm8250-epss-tsens-dvfs",
        "hx83121-iohid-workloop", "dual-ktz8866-backlight-orientation",
        "nanosic803-keyboard-hall", "qca6390-pcie0-uart-btbundle",
        "quad-cs35l41-tdm-ioa2", "dwc3-ps5169-usbc-host", "dual-bq27z561-battery",
        "bootprogress-11row-panel-diag",
    ],
}
(OUT / "build-report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
print(f"PASS: dagu board drivers archive ({len(objs)} units)", archive)

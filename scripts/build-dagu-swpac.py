#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile the Tier 2 (trap-once in-place patcher) and Tier 3 (EL0+EL1 trap emulator)
Software PAC runtime (`scripts/dagu-swpac/`) against the exact IOKit C++ ABI of this
XNU 12377 build, emitting `build/dagu-swpac/libDaguSwPac.a` for XNU_EXTRA_LD_ARCHIVES.

Adapted from 7HE-W0R1D/UniXNU-pipa-macos27 for Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC).
"""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys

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
    (p for p in (ROOT / "scripts/dagu-swpac", DEVICE / "scripts/dagu-swpac") if (p / "PipaSwPac.cpp").is_file()),
    ROOT / "scripts/dagu-swpac",
)
OUT = ROOT / "build/dagu-swpac"
OUT.mkdir(parents=True, exist_ok=True)

record_path = ROOT / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json"
if not record_path.is_file():
    raise SystemExit(f"build-dagu-swpac: missing compile record: {record_path}")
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
    # PipaSwPac.cpp uses explicit guarded inline ldr/str q0..q31 for live NEON register access
    # and therefore uses -mno-implicit-float (blocks compiler FP while permitting explicit inline Q load/store).
    fp_flag = "-mno-implicit-float" if source.name == "PipaSwPac.cpp" else "-mgeneral-regs-only"
    cmd.extend([
        "-DXNU_SW_PAC=1",
        fp_flag,
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter",
        "-Wno-c99-designator",
        "-Wno-reorder-init-list",
        "-Wno-deprecated-enum-enum-conversion",
        "-Wno-unnecessary-virtual-specifier",
        "-Wno-missing-designated-field-initializers",
        "-Wno-unknown-warning-option",
        "-I", str(SRC_DIR),
        "-I", str(ROOT / ".cache/xnu-work/osfmk"),
    ])
    return cmd


units = [
    (SRC_DIR / "PipaSwPacPatcher.cpp", OUT / "PipaSwPacPatcher.o"),
    (SRC_DIR / "PipaSwPac.cpp", OUT / "PipaSwPac.o"),
]

objs: list[Path] = []
for src, obj in units:
    if not src.is_file():
        raise SystemExit(f"build-dagu-swpac: missing source {src}")
    cmd = build_cmd(src, obj)
    (OUT / f"{src.stem}.compile-command.json").write_text(json.dumps(cmd, indent=2) + "\n", encoding="utf-8")
    res = subprocess.run(cmd, cwd=record["directory"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, timeout=180)
    (OUT / f"{src.stem}.compile.log").write_text(res.stdout, encoding="utf-8")
    if res.returncode != 0:
        raise SystemExit(f"build-dagu-swpac: failed compiling {src.name}:\n{res.stdout[-3500:]}")
    objs.append(obj)

archive = OUT / "libDaguSwPac.a"
archive.unlink(missing_ok=True)
for ar in (["xcrun", "ar"], ["ar"]):
    try:
        subprocess.run(ar + ["rcs", str(archive), *[str(o) for o in objs]], check=True, timeout=60)
        break
    except (subprocess.CalledProcessError, FileNotFoundError):
        continue
else:
    raise SystemExit("build-dagu-swpac: no usable ar tool found")

report = {
    "archive": str(archive),
    "archive_sha256": hashlib.sha256(archive.read_bytes()).hexdigest(),
    "objects": {o.name: hashlib.sha256(o.read_bytes()).hexdigest() for o in objs},
}
(OUT / "build-report.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
print("PASS: dagu SW-PAC Tier 2+3 archive", archive)

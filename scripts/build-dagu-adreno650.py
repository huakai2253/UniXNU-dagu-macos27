#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Build build/adreno650/libAdreno650.a (copied to build/adreno740/libAdreno740.a for
CONFIG_XNU_NATIVE_ADRENO): pure TurnipMetalCore Adreno 650 (SM8250-AC) Metal kernel driver
plus SM8250 GMU SMMU CB5 + HFI cold-start (A650Gmu.c).

Single optimal stack — zero legacy NativeAdreno GPU pipeline dual-track:
  - ArmSmmu4K (including ArmSmmu4KPaged dynamic 4 KiB GPU page tables)
  - AdrenoFirmware HFI kit + A650Gmu.c + minimal GMU SMMU CB5 allocator/VM (7 units)
  - DaguTurnipRings.cpp (Adreno 650 4-ring preemptive CP, PM4 Type 7)
  - DaguTurnipDevice.cpp (SM8250 GPU SMMU CB0 + TurnipMetalDevice IOKit service)
  - TurnipMetalCore (10 C++ units including DaguIOSurfaceBridge runtime kmod resolver)
"""
import json
import os
import re
import shutil
import subprocess
import sys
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
c_recipe = json.loads((ROOT / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/bsd/DEVELOPMENT/bsd_init.o.json").read_text().strip().rstrip(","))
cxx_recipe = json.loads((ROOT / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json").read_text().strip().rstrip(","))
out = ROOT / "build/adreno650"
out.mkdir(parents=True, exist_ok=True)

driver = next(
    (p for p in (DEVICE / "scripts/dagu-gpu/Adreno650", ROOT / "scripts/dagu-gpu/Adreno650") if (p / "DaguTurnipDevice.cpp").is_file()),
    DEVICE / "scripts/dagu-gpu/Adreno650",
)
turnip_dir = next(
    (p for p in (DEVICE / "scripts/dagu-gpu/TurnipMetalCore", ROOT / "scripts/dagu-gpu/TurnipMetalCore") if (p / "GpuDevice.cpp").is_file()),
    DEVICE / "scripts/dagu-gpu/TurnipMetalCore",
)
smmu_dir = next(
    (p for p in (DEVICE / "scripts/dagu-gpu/ArmSmmu4K", ROOT / "scripts/dagu-gpu/ArmSmmu4K") if (p / "ArmSmmu4KPaged.c").is_file()),
    DEVICE / "scripts/dagu-gpu/ArmSmmu4K",
)
gmu_c = next(
    (p for p in (DEVICE / "scripts/dagu-gpu/A650Gmu.c", ROOT / "scripts/dagu-gpu/A650Gmu.c") if p.is_file()),
    DEVICE / "scripts/dagu-gpu/A650Gmu.c",
)

sources = sorted(smmu_dir.glob("ArmSmmu4K*.c"))
sources += [ROOT / "kits/AdrenoFirmware" / (name + ".c") for name in ("AdrenoFirmware", "AdrenoHfi", "AdrenoHfiStartup", "AdrenoHfiVotes")]
sources += [gmu_c]
# Minimal SM8250 GMU SMMU CB5 + HFI backing (7 units) + pure Adreno 650 TurnipMetalCore bridge (2 units)
sources += [driver / (name + ".cpp") for name in (
    "NativeAdrenoGmuContext", "NativeAdrenoGmuMemory",
    "NativeAdrenoSmmuContext", "NativeAdrenoSmmuMemory",
    "NativeAdrenoMemory", "NativeAdrenoCpu", "NativeAdrenoVm",
    "DaguTurnipRings", "DaguTurnipDevice",
)]
# TurnipMetalCore kernel engine (10 units)
sources += [turnip_dir / (name + ".cpp") for name in (
    "DaguIOSurfaceBridge", "GpuCache", "GpuDevice", "GpuMemory", "GpuResidency",
    "GpuScheduler", "GpuSpace", "GpuSurfaceCache", "GpuUserClient", "GpuWindows",
)]

objects = []
for source in sources:
    if not source.is_file():
        sys.exit(f"build-dagu-adreno650: missing source {source}")
    recipe = c_recipe if source.suffix == ".c" else cxx_recipe
    obj = out / (source.stem + (".kit.o" if source.suffix == ".c" else ".o"))
    command, i = [], 0
    while i < len(recipe["arguments"]):
        value = recipe["arguments"][i]
        if value == recipe["file"]:
            command.append(str(source))
        elif value == "-o":
            command += ["-o", str(obj)]
            i += 1
        elif value in ("-MF", "-MT", "-MJ"):
            i += 1
        elif value == "-Xclang" and i + 1 < len(recipe["arguments"]) and recipe["arguments"][i + 1].startswith("-W"):
            i += 1
        elif not value.startswith("-W") and value not in ("-MD", "-MP"):
            command.append(value)
        i += 1
    command += [
        "-I", str(smmu_dir),
        "-I", str(ROOT / "kits/AdrenoFirmware"),
        "-I", str(gmu_c.parent),
        "-I", str(ROOT / ".cache/xnu-work/osfmk"),
        "-I", str(driver),
        "-I", str(turnip_dir),
        "-Wall", "-Wextra", "-Werror",
        "-Wno-unused-parameter", "-Wno-incompatible-sysroot", "-Wno-c99-designator",
        "-Wno-reorder-init-list", "-Wno-deprecated-enum-enum-conversion",
        "-Wno-unnecessary-virtual-specifier",
        "-Wno-missing-designated-field-initializers", "-Wno-unknown-warning-option",
    ]
    result = subprocess.run(command, cwd=recipe["directory"], capture_output=True, text=True)
    if result.returncode:
        sys.exit(str(source) + ":\n" + result.stderr[-2500:])
    objects.append(obj)

archive = out / "libAdreno650.a"
archive.unlink(missing_ok=True)
for ar in (["xcrun", "ar"], ["ar"]):
    try:
        subprocess.run(ar + ["rcs", archive, *objects], check=True)
        break
    except (subprocess.CalledProcessError, FileNotFoundError):
        continue
else:
    sys.exit("build-dagu-adreno650: no usable ar tool found")

# build-xnu-4k-baseline.sh hardcodes build/adreno740/libAdreno740.a when XNU_NATIVE_ADRENO=1.
compat_dir = ROOT / "build/adreno740"
compat_dir.mkdir(parents=True, exist_ok=True)
shutil.copyfile(archive, compat_dir / "libAdreno740.a")

nm_out = None
for nm_cmd in (["xcrun", "nm", "-gP", archive], ["llvm-nm", "-gP", archive], ["nm", "-gP", archive]):
    try:
        nm_out = subprocess.run(nm_cmd, capture_output=True, text=True, check=True).stdout
        break
    except (subprocess.CalledProcessError, FileNotFoundError):
        continue
if nm_out is None:
    sys.exit("build-dagu-adreno650: no usable nm tool found")

nm = nm_out.splitlines()
defined = {f.split()[0] for f in nm if len(f.split()) > 1 and f.split()[1] in "TSDBC"}
undefined = {f.split()[0] for f in nm if len(f.split()) > 1 and f.split()[1] == "U"}
missing = sorted(
    s for s in undefined - defined
    if re.search(r"NativeAdreno|native_adreno|ArmSmmu4K|AdrenoHfi|AdrenoFirmware|A650Gmu|Sheng|DaguTurnip|DaguIOSurface|GpuStart|GpuNewUserClient|GpuWindows|GpuSurfaceCache", s)
)
if missing:
    sys.exit("GPU/GMU/TurnipMetal symbols used but not built here: " + ", ".join(missing))

required = (
    "_DaguTurnipA650StartAndPublish",
    "_DaguTurnipA650HandleIrq",
    "_DaguTurnipA650Tick",
    "_ArmSmmu4KAttachStreams",
    "_ArmSmmu4KPagedInit",
    "_NativeAdrenoGmuContextBringupRoutes",
    "_NativeAdrenoGmuContextPayloads",
    "_A650GmuColdStart",
    "_A650GmuBuildStartup",
)
absent = [s for s in required if s not in defined]
if absent:
    sys.exit("Required definitions absent: " + ", ".join(absent))
print("PASS: %d pure TurnipMetalCore + A650 GMU objects archived" % len(objects))

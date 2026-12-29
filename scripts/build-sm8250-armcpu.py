#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause-Patent
"""Compile ArmCpu with dynamic GICD_TYPER SPI-IPI base for SM8250 (960 INTIDs -> 16-slot base 944).

Upstream UniXNU drivers/ArmCpu/ArmCpu.cpp hardcodes kIpiSpiBase = 1004/1008 (valid on
1020-INTID GICv3 distributors such as SM8550, out of range on SM8250's 960-INTID
GICv3, causing armcpu-spi-ipi=1 to deliver 0 IPIs). Stages ArmCpu.cpp with dynamic
armcpu_spi_ipi_base = ((capped & ~31U) - 16U) (= 944 on SM8250, 1004 on SM8550).

Adapted from 7HE-W0R1D/UniXNU-pipa-macos27 for Xiaomi Pad 5 Pro 12.4 (dagu, SM8250-AC).
"""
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
sys.path.insert(0, str(ROOT / "scripts"))
from kernel_target import TRIPLE, check_object
src_orig = ROOT / "drivers/ArmCpu/ArmCpu.cpp"
if not src_orig.is_file():
    sys.exit(f"build-sm8250-armcpu: missing {src_orig}")

out = ROOT / "build/armcpu"
out.mkdir(parents=True, exist_ok=True)

text = src_orig.read_text(encoding="utf-8")
if "volatile uint32_t armcpu_spi_ipi_base" not in text:
    import re
    # Replace hardcoded kIpiSpiBase (1004 or 1008) with dynamic armcpu_spi_ipi_base
    # computed from GICD_TYPER: 1004 on 1020-INTID SM8550, 944 on 960-INTID SM8250
    # (16 contiguous SPIs strictly within one 32-bit GICD word and < interrupts).
    base_decl = re.search(r"static const uint32_t kIpiSpiBase\s*=\s*\d+;[^\n]*", text)
    if not base_decl:
        sys.exit("build-sm8250-armcpu: could not locate kIpiSpiBase declaration in ArmCpu.cpp")
    text = text.replace(
        base_decl.group(0),
        "volatile uint32_t armcpu_spi_ipi_base = 944; // Dynamic GICD SPI-IPI base (1004 on SM8550, 944 on SM8250)",
        1,
    )
    # Remove compile-time static_assert on kIpiSpiBase (now computed dynamically from GICD_TYPER)
    text = re.sub(
        r"static_assert\s*\(\s*kIpiSpiBase[\s\S]*?;\s*\n",
        "",
        text,
        count=1,
    )
    # Compute armcpu_spi_ipi_base right after reading GICD_TYPER interrupts count
    gic_anchor = "unsigned interrupts = ((read32 (dist, 4) & 31) + 1) * 32;"
    if gic_anchor not in text:
        sys.exit("build-sm8250-armcpu: missing GICD_TYPER interrupts calculation in ArmCpu.cpp")
    text = text.replace(
        gic_anchor,
        gic_anchor + "\n"
        "  unsigned capped = interrupts > 1020 ? 1020 : interrupts;\n"
        "  armcpu_spi_ipi_base = capped >= 1020 ? 1004U : (capped >= 64U ? ((capped & ~31U) - 16U) : 0U);",
        1,
    )
    # Replace all remaining runtime references to kIpiSpiBase with armcpu_spi_ipi_base
    text = re.sub(r"\bkIpiSpiBase\b", "armcpu_spi_ipi_base", text)

staged = out / "ArmCpu.cpp"
staged.write_text(text, encoding="utf-8")

recipe = ROOT / "build/xnu/ios-obj/DEVELOPMENT_ARM64_BCM2837/iokit/DEVELOPMENT/IOPlatformExpert.cpo.json"
record = json.loads(recipe.read_text(encoding="utf-8").strip().rstrip(","))
destination = out / "ArmCpu.o"
arguments = record["arguments"]
command = []
index = 0
while index < len(arguments):
    value = arguments[index]
    if value == record["file"]:
        command.append(str(staged))
    elif value in ("-o", "-MF", "-MT", "-MJ"):
        if value == "-o":
            command.extend(["-o", str(destination)])
        index += 1
    elif value == "-Xclang" and index + 1 < len(arguments) and arguments[index + 1].startswith("-W"):
        index += 1
    elif not value.startswith("-W") and value not in ("-MD", "-MP"):
        command.append(value)
    index += 1
command.extend([
    "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter",
    "-Wno-c99-designator", "-Wno-reorder-init-list", "-Wno-deprecated-enum-enum-conversion",
    "-Wno-unnecessary-virtual-specifier",
    "-I", str(src_orig.parent),
    "-I", str(ROOT / ".cache/xnu-work/osfmk"),
])
(out / "compile-command.json").write_text(json.dumps(command, indent=2) + "\n", encoding="utf-8")
result = subprocess.run(command, cwd=record["directory"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
(out / "compile.log").write_text(result.stdout, encoding="utf-8")
if result.returncode:
    raise SystemExit(result.stdout[-3500:])
check_object(destination.read_bytes(), "ArmCpu")
archive = out / "libArmCpu.a"
archive.unlink(missing_ok=True)
for ar in (["xcrun", "ar"], ["ar"]):
    try:
        subprocess.run(ar + ["rcs", str(archive), str(destination)], check=True)
        break
    except (subprocess.CalledProcessError, FileNotFoundError):
        continue
else:
    raise SystemExit("build-sm8250-armcpu: no usable ar tool found")
print(f"PASS: ArmCpu (SM8250 dynamic 16-slot GICD SPI-IPI base 944) -Werror build and {TRIPLE} audit")

#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Single canonical end-to-end verification & static audit suite for Xiaomi Pad 5 Pro 12.4
# (dagu / 22081281AC, SM8250-AC) macOS 27.3.
#
# Runs (in WSL2 / Ubuntu Linux with clang, clang++, llvm-nm, llvm-objdump, dtc, python3):
#   1. Device toolkit self-test + safe-boot dry-run (real 194 KiB QCA6390 BT bundle + UEFI img)
#   2. All 9 C++17 XNU board drivers + AOP cmd-db + TZ SCM PAS + LLCC/UBWC4 + DVFS under ASan/UBSan
#   3. Stage 2 macOS userland (3 daemons under ASan/UBSan + APFS Data tree merge + NGPUADD2 round-trip)
#   4. Graphical UEFI Boot Menu + Boot Guard (ASan/UBSan)
#   5. Local Offline A/B Incremental Updater (trial -> 2x fail auto-rollback -> healthy commit -> tamper block)
#   6. TWRP-Style Touch Recovery UI + OEM Partition Firewall (ASan/UBSan + AArch64 ELF + init sh -n)
#   7. Core-XNU AArch64 .o compile & binary static audit (0 static ctors, 0 unresolved dagu_*, 0 FP/NEON)
#   8. NativeAdrenoA650Pipeline.cpp AArch64 .o compile & static audit (real Adreno650 + ArmSmmu4K headers)
#   9. Full scripts/check-dagu.py --verbose & official porting-record.py check (if available)
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DRV="$ROOT/scripts/dagu-drivers"
STUBS="$DRV/host_xnu_stubs"
PR="${PORTING_RECORD_PY:-$ROOT/../UniXNU/scripts/porting-record.py}"

UNITS=(
  DaguBoardDrivers.cpp
  DaguGpuProbe.cpp
  DaguTouchHidService.cpp
  DaguBacklightService.cpp
  DaguKeyboardService.cpp
  DaguAudioService.cpp
  DaguWirelessService.cpp
  DaguUsbCService.cpp
  DaguPowerService.cpp
)

TMPWORK="$(mktemp -d)"
trap 'rm -rf "$TMPWORK"' EXIT

echo "=== [1/9] Device toolkit & 26C91 IPSW member fetcher self-test ==="
python3 "$ROOT/scripts/dagu-device-toolkit.py" self-test
python3 "$ROOT/scripts/fetch-macos-ipsw-members.py" --self-test
if [[ -f "$ROOT/out/uefi/Mu-dagu-DEBUG.img" ]]; then
  python3 "$ROOT/scripts/dagu-device-toolkit.py" safe-boot --dry-run
fi

echo "=== [2/9] 9 C++17 XNU drivers + Pure-C SelfTest + AOP cmd-db + SCM PAS + LLCC/UBWC4 + DVFS (ASan/UBSan) ==="
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer \
  -I "$DRV" "$DRV/DaguDriversSelfTest.c" -o "$TMPWORK/dagu_c_selftest"
"$TMPWORK/dagu_c_selftest"
SRC_ARGS=()
for u in "${UNITS[@]}"; do SRC_ARGS+=("$DRV/$u"); done
clang++ -std=c++17 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer \
  -I "$STUBS" -I "$DRV" "${SRC_ARGS[@]}" "$STUBS/DaguBoardDriversHostTest.cpp" -o "$TMPWORK/dagu_9svc_test"
DAGU_BT_BUNDLE="$ROOT/out/dagu-bt-firmware.bin" "$TMPWORK/dagu_9svc_test"

echo "=== [3/9] macOS userland overlay, 3 LaunchDaemons (ASan/UBSan), APFS merge & NGPUADD2 ==="
python3 "$ROOT/scripts/build-dagu-userland.py" --mode host

echo "=== [4/9] Graphical UEFI Boot Menu + Boot Guard (ASan/UBSan) ==="
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer \
  -I "$DRV" -I "$ROOT/scripts/dagu-bootmenu" \
  "$ROOT/scripts/dagu-bootmenu/host_bootmenu_test.c" -o "$TMPWORK/dagu_bootmenu_test"
"$TMPWORK/dagu_bootmenu_test"

echo "=== [5/9] Local offline A/B incremental updater self-test ==="
python3 "$ROOT/scripts/dagu-updater/dagu-updater.py" self-test

echo "=== [6/9] Touch Recovery UI + OEM Partition Firewall (ASan/UBSan + AArch64 ELF) ==="
sh -n "$ROOT/scripts/dagu-recovery/init"
clang -std=c11 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer \
  -I "$DRV" -I "$ROOT/scripts/dagu-bootmenu" -I "$ROOT/scripts/dagu-recovery" \
  "$ROOT/scripts/dagu-recovery/dagu_recovery_ui.c" -o "$TMPWORK/dagu_recovery_test"
"$TMPWORK/dagu_recovery_test" --self-test
if command -v aarch64-linux-gnu-gcc >/dev/null 2>&1; then
  if aarch64-linux-gnu-gcc -std=c11 -O2 -static -Wall -Wextra -Werror \
      -I "$DRV" -I "$ROOT/scripts/dagu-bootmenu" -I "$ROOT/scripts/dagu-recovery" \
      "$ROOT/scripts/dagu-recovery/dagu_recovery_ui.c" -o "$ROOT/out/dagu-recovery-ui-aarch64" 2>/dev/null; then
    echo "  Recovery AArch64 ELF: built static (-static)"
  else
    aarch64-linux-gnu-gcc -std=c11 -O2 -Wall -Wextra -Werror \
      -I "$DRV" -I "$ROOT/scripts/dagu-bootmenu" -I "$ROOT/scripts/dagu-recovery" \
      "$ROOT/scripts/dagu-recovery/dagu_recovery_ui.c" -o "$ROOT/out/dagu-recovery-ui-aarch64"
    echo "  WARN: Recovery AArch64 ELF built dynamically (install libc6-dev-arm64-cross static libs for initramfs)"
  fi
fi

echo "=== [7/9] Core-XNU (no IOHIDFamily) AArch64 .o compile & binary static audit ==="
NOHID="$TMPWORK/nohid_stubs"
mkdir -p "$NOHID/IOKit" "$NOHID/libkern"
cp "$STUBS/IOKit/"*.h "$NOHID/IOKit/"
cp "$STUBS/libkern/"*.h "$NOHID/libkern/"
OBJS=()
for u in "${UNITS[@]}"; do
  o="$TMPWORK/${u%.cpp}.o"
  clang++ --target=aarch64-linux-gnu -std=c++17 -O2 -Wall -Wextra -Werror -mgeneral-regs-only \
    -I "$NOHID" -I "$DRV" -c "$DRV/$u" -o "$o"
  OBJS+=("$o")
done
echo "  Core-XNU AArch64 .o compile: ${#OBJS[@]}/${#UNITS[@]} OK"
CTORS="$(llvm-nm -C "${OBJS[@]}" | grep -E '__cxx_global_var_init|__cxa_atexit|_GLOBAL__sub_I' || true)"
INITARR="$(llvm-readelf -S "${OBJS[@]}" 2>/dev/null | grep -E '\.init_array|\.ctors' || true)"
[[ -z "$CTORS" && -z "$INITARR" ]] || { echo "FAIL: static C++ constructors/.init_array found: $CTORS $INITARR" >&2; exit 1; }
echo "  Static C++ constructors / __cxa_atexit / .init_array: [NONE]"
DEF="$(llvm-nm -gP "${OBJS[@]}" | awk '$2 ~ /^[TDBRSW]$/ {print $1}' | sort -u)"
UNDEF="$(llvm-nm -gP "${OBJS[@]}" | awk '$2 == "U" && $1 ~ /^dagu_/ {print $1}' | sort -u)"
MISS="$(comm -23 <(printf '%s\n' "$UNDEF") <(printf '%s\n' "$DEF") | sed '/^$/d' || true)"
[[ -z "$MISS" ]] || { echo "FAIL: unresolved internal dagu_* symbols: $MISS" >&2; exit 1; }
echo "  Unresolved internal dagu_* symbols: [NONE]"
FP_RE='\b(fadd|fsub|fmul|fdiv|scvtf|fcvt|fmov|ld1|st1|dup|movi|umov|ins|v[0-9]+\.)|\b(ldr|str|ldp|stp)\s+[qds][0-9]+'
FP="$(llvm-objdump -d "${OBJS[@]}" | grep -E "$FP_RE" || true)"
[[ -z "$FP" ]] || { echo "FAIL: FP/NEON instructions found: $FP" >&2; exit 1; }
echo "  FP/NEON instructions (-mgeneral-regs-only): [NONE]"

echo "=== [8/9] NativeAdrenoA650Pipeline.cpp AArch64 .o compile & static audit ==="
PSTUB="$TMPWORK/pipe_stubs"
mkdir -p "$PSTUB/IOKit" "$PSTUB/kern"
cp "$STUBS/IOKit/"*.h "$PSTUB/IOKit/"
cat > "$PSTUB/IOKit/IOMemoryDescriptor.h" << 'EOF'
#pragma once
#include <stdint.h>
#include <stddef.h>
typedef uint64_t IOPhysicalAddress;
typedef size_t   IOByteCount;
typedef uint32_t IODirection;
typedef uint32_t IOOptionBits;
enum { kIODirectionOut = 2U, kIODirectionInOut = 3U, kIOMapInhibitCache = 0x400U };
class IOMemoryMap {
public:
    uintptr_t getVirtualAddress() const;
    void release();
};
class IOMemoryDescriptor {
public:
    static IOMemoryDescriptor *withPhysicalAddress(IOPhysicalAddress, IOByteCount, IODirection);
    IOMemoryMap *map(IOOptionBits = 0);
    void release();
};
EOF
cat >> "$PSTUB/IOKit/IOLib.h" << 'EOF'
#define IONewData(type, count) new type[count]
#define IODeleteData(ptr, type, count) delete[] (ptr)
EOF
cat > "$PSTUB/IOKit/IOTypes.h" << 'EOF'
#pragma once
#include <stdint.h>
typedef int32_t IOReturn;
typedef uint32_t UInt32;
typedef uint64_t IOPhysicalAddress;
typedef uint64_t IOByteCount;
enum {
    kIOReturnSuccess = 0, kIOReturnError = -1, kIOReturnNoMemory = -2,
    kIOReturnBadArgument = -3, kIOReturnNotReady = -4, kIOReturnNoSpace = -5,
    kIOReturnIOError = -6, kIOReturnTimeout = -7, kIOReturnBusy = -8, kIOReturnUnsupported = -9
};
EOF
cat > "$PSTUB/kern/clock.h" << 'EOF'
#pragma once
#include <stdint.h>
extern "C" void clock_get_uptime(uint64_t *);
extern "C" void absolutetime_to_nanoseconds(uint64_t, uint64_t *);
EOF
clang++ --target=aarch64-linux-gnu -std=c++17 -O2 -Wall -Wextra -Werror -mgeneral-regs-only \
  -I "$PSTUB" -I "$ROOT/scripts/dagu-gpu/Adreno650" -I "$ROOT/scripts/dagu-gpu/ArmSmmu4K" \
  -c "$ROOT/scripts/dagu-gpu/Adreno650/NativeAdrenoA650Pipeline.cpp" -o "$TMPWORK/NativeAdrenoA650Pipeline.o"
PCTORS="$(llvm-nm -C "$TMPWORK/NativeAdrenoA650Pipeline.o" | grep -E '__cxx_global_var_init|__cxa_atexit|_GLOBAL__sub_I' || true)"
PINIT="$(llvm-readelf -S "$TMPWORK/NativeAdrenoA650Pipeline.o" 2>/dev/null | grep -E '\.init_array|\.ctors' || true)"
PFP="$(llvm-objdump -d "$TMPWORK/NativeAdrenoA650Pipeline.o" | grep -E "$FP_RE" || true)"
PNEW="$(llvm-nm -gP "$TMPWORK/NativeAdrenoA650Pipeline.o" | awk '$2 == "U" && $1 ~ /^_?(_Znwm|_Znam|_ZdlPv|_ZdaPv)$/' || true)"
[[ -z "$PCTORS" && -z "$PINIT" && -z "$PFP" && -z "$PNEW" ]] || { echo "FAIL: NativeAdrenoA650Pipeline static audit failed (ctors=$PCTORS init=$PINIT fp=$PFP new=$PNEW)" >&2; exit 1; }
echo "  NativeAdrenoA650Pipeline.o: OK (0 static ctors, 0 FP/NEON, 0 global operator new/delete)"

echo "=== [9/9] Full check-dagu.py --verbose & porting-record.py ==="
python3 "$ROOT/scripts/check-dagu.py" --verbose --json "$ROOT/out/dagu-diagnostics.json"
if [[ -f "$PR" ]]; then
  python3 "$PR" check --device "$ROOT"
else
  echo "  NOTE: porting-record.py not found at $PR (set PORTING_RECORD_PY to run external schema check)"
fi
echo "VERIFY_ALL_PASS"

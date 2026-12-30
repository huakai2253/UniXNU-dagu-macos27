#!/usr/bin/env bash
# SPDX-License-Identifier: BSD-2-Clause-Patent
# Runs TurnipMetal's official kernel core contract test suite (paged-boundaries,
# gpu-device, sparse-memory) under ASan/UBSan against:
#   1) TurnipMetal's reference fake GpuMachine (validates vendored TurnipMetalCore)
#   2) dagu's real Adreno 650 4-ring CP hardware model (DaguTurnipRings + DaguTurnipGpuMachine.h)
set -euo pipefail

GPU_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
MODE="${1:-fake}"
OUT="$(mktemp -d)"
trap 'rm -rf "$OUT"' EXIT

mkdir -p "$OUT/host/IOKit" "$OUT/host/libkern/c++" "$OUT/obj"
for h in IOKit/IOTypes.h IOKit/IOReturn.h IOKit/IOLib.h IOKit/IOBufferMemoryDescriptor.h libkern/c++/OSObject.h; do
  printf '#include "GpuHost.h"\n' > "$OUT/host/$h"
done

COMMON_FLAGS=(
  -O1 -DGPU_HOST_TEST -Wall -Wextra -Werror
  -fsanitize=address,undefined -fno-sanitize-recover=all
  -isystem "$OUT/host"
)

# 1. ArmSmmu4KPaged boundary tests
clang -std=c11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -fno-sanitize-recover=all \
  -I "$GPU_DIR/ArmSmmu4K" \
  "$GPU_DIR/ArmSmmu4K/ArmSmmu4K.c" \
  "$GPU_DIR/ArmSmmu4K/ArmSmmu4KPaged.c" \
  "$GPU_DIR/tests/turnip/paged-boundaries.c" \
  -o "$OUT/test_paged"
"$OUT/test_paged"

run_suite() {
  local label="$1"
  local machine_inc="$2"
  shift 2
  local extra_srcs=("$@")
  local objdir="$OUT/obj_${label}"
  mkdir -p "$objdir"

  local inc_flags=(
    -I "$machine_inc"
    -I "$GPU_DIR/tests/turnip"
    -I "$GPU_DIR/TurnipMetalCore"
    -I "$GPU_DIR/ArmSmmu4K"
    -I "$GPU_DIR/Adreno650"
  )

  clang -std=c11 "${COMMON_FLAGS[@]}" "${inc_flags[@]}" -c "$GPU_DIR/ArmSmmu4K/ArmSmmu4K.c" -o "$objdir/ArmSmmu4K.o"
  clang -std=c11 "${COMMON_FLAGS[@]}" "${inc_flags[@]}" -c "$GPU_DIR/ArmSmmu4K/ArmSmmu4KPaged.c" -o "$objdir/ArmSmmu4KPaged.o"

  for f in GpuDevice GpuMemory GpuResidency GpuScheduler GpuSpace GpuSurfaceCache; do
    clang++ -std=c++20 "${COMMON_FLAGS[@]}" "${inc_flags[@]}" -c "$GPU_DIR/TurnipMetalCore/$f.cpp" -o "$objdir/$f.o"
  done
  clang++ -std=c++20 "${COMMON_FLAGS[@]}" "${inc_flags[@]}" -c "$GPU_DIR/tests/turnip/HostSched.cpp" -o "$objdir/HostSched.o"

  for src in "${extra_srcs[@]}"; do
    local base
    base="$(basename "$src" .cpp)"
    clang++ -std=c++20 "${COMMON_FLAGS[@]}" "${inc_flags[@]}" -c "$src" -o "$objdir/${base}.o"
  done

  for t in gpu-device sparse-memory; do
    clang++ -std=c++20 "${COMMON_FLAGS[@]}" "${inc_flags[@]}" \
      "$GPU_DIR/tests/turnip/$t.cpp" "$objdir"/*.o -lpthread -o "$OUT/${label}_${t}"
    echo "  [$label] running $t ..."
    ASAN_OPTIONS=detect_leaks=0 "$OUT/${label}_${t}"
  done
  echo "PASS: TurnipMetalCore [$label] gpu-device + sparse-memory"
}

if [[ "$MODE" == "fake" || "$MODE" == "all" ]]; then
  run_suite fake "$GPU_DIR/tests/turnip/fake"
fi
if [[ "$MODE" == "a650" || "$MODE" == "all" ]]; then
  run_suite a650 "$GPU_DIR/tests/a650" "$GPU_DIR/Adreno650/DaguTurnipRings.cpp"
fi

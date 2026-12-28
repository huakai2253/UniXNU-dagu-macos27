#!/usr/bin/env bash
# Local WSL / Ubuntu / Debian Linux setup & build script for dagu Mu-Silicium UEFI.
#
# Usage:
#   # 1. Install build tools, Python venv, and initialize uefi-dagu submodules:
#   ./scripts/build-uefi-wsl.sh --setup
#
#   # 2. Build standalone UEFI boot.img (smoke test before xbl.elf is imported):
#   ./scripts/build-uefi-wsl.sh --build --allow-no-vendor
#
#   # 3. Build device-bootable UEFI boot.img after importing stock xbl.elf:
#   python3 scripts/import-dagu-xbl.py --xbl /path/to/xbl.elf --uefi uefi-dagu --fetch-uefireader
#   ./scripts/build-uefi-wsl.sh --build --target DEBUG
#
#   # 4. Build UniXNU-enabled UEFI FD + boot.img in WSL (requires sibling UniXNU checkout):
#   ./scripts/build-uefi-wsl.sh --build --unixnu ../UniXNU --target DEBUG
#
set -euo pipefail

DEVICE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
UEFI_DIR="${UNIXNU_UEFI:-$DEVICE_DIR/uefi-dagu}"
UNIXNU_DIR="${UNIXNU_ROOT:-}"
TARGET="DEBUG"
ACTION=""
ALLOW_NO_VENDOR=0
CLEAN=0
MINIMAL_SUBMODULES=1
VENV_DIR="$DEVICE_DIR/.cache/uefi-venv"
OUT_DIR="$DEVICE_DIR/out/uefi"

usage() {
  cat <<'EOF'
Usage: scripts/build-uefi-wsl.sh <--setup | --build> [options]

Actions:
  --setup               Install Ubuntu/Debian build dependencies, Python venv, and uefi-dagu submodules
  --build               Run preflight, compile BootShim + SILICIUM_UEFI.fd, and pack out/uefi/Mu-dagu.img

Options:
  --uefi DIR            Path to uefi-dagu checkout (default: ./uefi-dagu)
  --unixnu DIR          Path to UniXNU checkout to embed UniXNUPkg + DarwinBootPkg
  --target DEBUG|RELEASE  EDK II build target (default: DEBUG)
  --allow-no-vendor     Allow compile-smoke build without Binaries/dagu/ (NOT device-bootable)
  --clean               Remove previous Build/daguPkg before building
  --all-submodules      Also initialize optional Project-Silicium/Device-Binaries submodule
  -h, --help            Show this help
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --setup) ACTION="setup"; shift ;;
    --build) ACTION="build"; shift ;;
    --uefi) UEFI_DIR="$(cd "$2" && pwd)"; shift 2 ;;
    --unixnu) UNIXNU_DIR="$(cd "$2" && pwd)"; shift 2 ;;
    --target) TARGET="$2"; shift 2 ;;
    --allow-no-vendor) ALLOW_NO_VENDOR=1; shift ;;
    --clean) CLEAN=1; shift ;;
    --all-submodules) MINIMAL_SUBMODULES=0; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "Unknown option: $1" >&2; usage; exit 1 ;;
  esac
done

[[ -n "$ACTION" ]] || { usage; exit 1; }
[[ -d "$UEFI_DIR" ]] || { echo "FAIL: uefi-dagu directory not found: $UEFI_DIR" >&2; exit 1; }

setup_env() {
  local SUDO=""
  if [[ "$(id -u)" -ne 0 ]]; then
    SUDO="sudo"
  fi
  echo "==> Installing Linux UEFI build dependencies (apt)..."
  export DEBIAN_FRONTEND=noninteractive
  $SUDO apt-get update
  $SUDO apt-get install -y \
    build-essential clang lld llvm nasm acpica-tools uuid-dev device-tree-compiler \
    git curl mtools gettext python3 python3-pip python3-venv \
    gcc-aarch64-linux-gnu mono-devel

  git config --global --add safe.directory "$DEVICE_DIR" || true
  git config --global --add safe.directory "$UEFI_DIR" || true

  echo "==> Creating Python virtual environment at $VENV_DIR..."
  python3 -m venv "$VENV_DIR"
  "$VENV_DIR/bin/pip" install --upgrade pip
  "$VENV_DIR/bin/pip" install -r "$UEFI_DIR/pip-requirements.txt"

  echo "==> Initializing uefi-dagu submodules..."
  if [[ "$MINIMAL_SUBMODULES" -eq 1 ]]; then
    git -C "$UEFI_DIR" submodule update --init --recursive --depth 1 --jobs 6 -- \
      Common/Mu \
      Common/Mu_OEM_Sample \
      Mu_Basecore \
      Silicium-ACPI \
      Silicon/Silicium/OpensslPkg/Library/OpensslLib/openssl
  else
    git -C "$UEFI_DIR" submodule update --init --recursive --depth 1 --jobs 6
  fi

  echo "PASS: WSL/Linux UEFI build environment ready."
  echo "Next: import stock dagu xbl.elf (scripts/import-dagu-xbl.py) or test build with --build --allow-no-vendor."
}

verify_boot_img() {
  local img="$1"
  local fd="$2"
  local dtb="$3"
  python3 - "$img" "$fd" "$dtb" <<'PY'
import hashlib, pathlib, struct, sys, zlib
img_path, fd_path, dtb_path = map(pathlib.Path, sys.argv[1:4])
data = img_path.read_bytes()
assert data[:8] == b"ANDROID!", "missing ANDROID! magic"
ksize, kaddr, rsize, raddr, ssize, _, tags, page, hver, _ = struct.unpack_from("<10I", data, 8)
assert page in (2048, 4096), f"unexpected page size {page}"
kernel = data[page:page + ksize]
dec = zlib.decompressobj(16 + zlib.MAX_WBITS)
combined = dec.decompress(kernel)
assert dec.eof, "gzip stream incomplete"
dtb = dec.unused_data
assert dtb == dtb_path.read_bytes(), "appended DTB mismatch"
fd_bytes = fd_path.read_bytes()
assert combined.endswith(fd_bytes), "FD payload mismatch inside gzip stream"
shim = combined[:-len(fd_bytes)]
assert shim[56:60] == b"ARM\x64", "BootShim ARM64 magic missing"
print(f"PASS: verified {img_path.name} ({len(data)} bytes, hdr v{hver}, shim {len(shim)} B, FD {len(fd_bytes):#x} B, sha256 {hashlib.sha256(data).hexdigest()[:16]})")
PY
}

build_uefi() {
  local py="python3"
  if [[ -x "$VENV_DIR/bin/python3" ]]; then
    py="$VENV_DIR/bin/python3"
  fi

  local preflight_args=(--uefi "$UEFI_DIR" --device "$DEVICE_DIR")
  if [[ "$ALLOW_NO_VENDOR" -eq 1 ]]; then
    preflight_args+=(--allow-no-vendor)
    export ALLOW_NO_VENDOR=1
  fi
  if [[ -n "$UNIXNU_DIR" ]]; then
    export UNIXNU_ROOT="$UNIXNU_DIR"
    export STANDALONE_UEFI=0
  else
    export STANDALONE_UEFI=1
    preflight_args+=(--standalone)
  fi

  echo "==> Running dagu firmware preflight..."
  "$py" "$DEVICE_DIR/scripts/preflight-dagu-firmware.py" "${preflight_args[@]}"

  echo "==> Building Mu-Silicium UEFI for dagu ($TARGET)..."
  export CLANGPDB_AARCH64_PREFIX=aarch64-linux-gnu-
  local build_args=(-d dagu -r "$TARGET")
  if [[ "$CLEAN" -eq 1 ]]; then
    build_args+=(-c)
  fi
  (
    cd "$UEFI_DIR"
    "$py" build_uefi.py "${build_args[@]}"
  )

  local fd="$UEFI_DIR/Build/daguPkg/${TARGET}_CLANGPDB/FV/SILICIUM_UEFI.fd"
  local img="$UEFI_DIR/Mu-dagu.img"
  local dtb="$UEFI_DIR/Resources/DTBs/dagu.dtb"
  [[ -f "$fd" ]] || { echo "FAIL: missing built FD: $fd" >&2; exit 1; }
  [[ -f "$img" ]] || { echo "FAIL: missing built boot image: $img" >&2; exit 1; }

  mkdir -p "$OUT_DIR"
  cp -f "$fd" "$OUT_DIR/SILICIUM_UEFI-${TARGET}.fd"
  cp -f "$img" "$OUT_DIR/Mu-dagu-${TARGET}.img"

  verify_boot_img "$OUT_DIR/Mu-dagu-${TARGET}.img" "$OUT_DIR/SILICIUM_UEFI-${TARGET}.fd" "$dtb"

  if [[ "$ALLOW_NO_VENDOR" -eq 1 && ! -d "$UEFI_DIR/Binaries/dagu" ]]; then
    echo "NOTE: Built in --allow-no-vendor compile-smoke mode. Import stock xbl.elf before booting on hardware."
  elif [[ "$STANDALONE_UEFI" -eq 1 ]]; then
    echo "WARNING: Built in STANDALONE_UEFI=1 mode (no --unixnu supplied)."
    echo "         UniXNUPkg + DarwinBootPkg are NOT embedded; this image cannot boot macOS 27.3."
    echo "         Pass --unixnu /path/to/UniXNU to build a macOS-capable UEFI image."
    echo "         Standalone UEFI smoke boot (never flashes partitions):"
    echo "           fastboot boot $OUT_DIR/Mu-dagu-${TARGET}.img"
  else
    echo "Ready for one-shot RAM boot test (never flashes partitions):"
    echo "  fastboot boot $OUT_DIR/Mu-dagu-${TARGET}.img"
  fi
}

case "$ACTION" in
  setup) setup_env ;;
  build) build_uefi ;;
esac

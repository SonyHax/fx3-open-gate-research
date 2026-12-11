#!/bin/bash
# FX3 7.02 Custom Boot Splash Uploader (/setting/opengate_boot.rle)
# Writes ONLY /setting/opengate_boot.rle (0 writes to /usr). Survives SD card swaps & formatting.
set -euo pipefail
cd "$(dirname "$0")" || exit 1

KIT_DIR="${FX3_KIT_DIR:-$PWD/../../fx3-open-gate-test}"
USB_PY="${FX3_USB_PYTHON:-$KIT_DIR/macos/.venv/bin/python}"
ZIG_PY="${FX3_ZIG_PYTHON:-$PWD/../.venv/bin/python}"

if [ ! -x "$USB_PY" ]; then
  echo "ERROR: Could not find fx3-open-gate-test macOS USB Python venv at: $USB_PY"
  echo "Run setup_and_build.command or set FX3_KIT_DIR=/path/to/fx3-open-gate-test."
  read -r -p "Press Return to close. "
  exit 1
fi
if [ ! -x "$ZIG_PY" ]; then
  ZIG_PY="$(command -v python3)"
fi

echo "================================================================"
echo "  FX3 7.02 Custom Boot Splash Uploader (/setting/opengate_boot.rle)"
echo "  - Writes ONLY /setting/opengate_boot.rle (0 writes to /usr)"
echo "  - Survives SD card swaps & in-camera formatting"
echo "================================================================"
echo ""

IMG="${1:-}"
EXTRA_ARGS=()

if [ -z "$IMG" ]; then
  echo "Drag and drop any PNG/JPG/BMP onto this window and press Return"
  echo "(or type 'clear' to remove the boot splash completely):"
  read -r IMG
  IMG="${IMG%\"}"
  IMG="${IMG#\"}"
  IMG="${IMG%\'}"
  IMG="${IMG#\'}"
  IMG="$(echo "$IMG" | sed 's/\\ / /g' | sed 's/[[:space:]]*$//')"
fi

OUT="$PWD/out"

if [ "$IMG" = "clear" ] || [ "$IMG" = "--clear" ]; then
  echo ""
  echo "Preparing to REMOVE /setting/opengate_boot.rle..."
  echo "1. Confirm FX3 (Ver. 7.02) is powered ON in PHOTO mode, USB-C plugged in (~3s)."
  echo "2. macOS asks for your password: USB driver takeover needs admin rights."
  echo ""
  sudo /bin/bash -c 'trap : INT; out=$1; kit=$2; usb=$3; zig=$4; shift 4
    FX3_KIT_DIR="$kit" FX3_USB_PYTHON="$usb" FX3_ZIG_PYTHON="$zig" "$@"
    status=$?
    [ -d "$out" ] && chown -R "$SUDO_UID:$SUDO_GID" "$out"
    rm -f "$PWD/libJit_fx3_logo.so"
    exit $status' run "$OUT" "$KIT_DIR" "$USB_PY" "$ZIG_PY" "$ZIG_PY" "$PWD/set_boot_logo.py" --clear --go
  status=$?
else
  if [ ! -f "$IMG" ]; then
    echo "File not found: $IMG"
    read -r -p "Press Return to close. "
    exit 1
  fi
  echo ""
  echo "Invert logo colors? (Type y for dark/black logos on transparent PNGs, or press Return for normal):"
  read -r INV
  if [ "$INV" = "y" ] || [ "$INV" = "Y" ]; then
    EXTRA_ARGS+=(--invert)
  fi
  echo ""
  echo "1. Confirm FX3 (Ver. 7.02) is powered ON in PHOTO mode, USB-C plugged in (~3s)."
  echo "2. macOS asks for your password: USB driver takeover needs admin rights."
  echo ""
  sudo /bin/bash -c 'trap : INT; out=$1; kit=$2; usb=$3; zig=$4; shift 4
    FX3_KIT_DIR="$kit" FX3_USB_PYTHON="$usb" FX3_ZIG_PYTHON="$zig" "$@"
    status=$?
    [ -d "$out" ] && chown -R "$SUDO_UID:$SUDO_GID" "$out"
    rm -f "$PWD/libJit_fx3_logo.so"
    exit $status' run "$OUT" "$KIT_DIR" "$USB_PY" "$ZIG_PY" "$ZIG_PY" "$PWD/set_boot_logo.py" "$IMG" ${EXTRA_ARGS[@]+"${EXTRA_ARGS[@]}"} --go
  status=$?
fi

echo ""
echo "Done! Unplug USB-C, power FX3 OFF -> ON (Photo mode) to see your boot splash."
read -r -p "Press Return to close. "
exit "$status"

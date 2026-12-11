#!/bin/bash
# FX3 7.02 Guarded Permanent Open-Gate Uninstaller (100% Factory Stock Restore)
# Stops /setting/opengated, restores /usr/bin/startBTCore.sh strictly IN-PLACE back to exact 503-byte
# factory stock (SHA-256 verified), removes /setting/opengated & /setting/open_gate.dat, remounts /usr RO.
cd "$(dirname "$0")" || exit 1
KIT_DIR="${FX3_KIT_DIR:-$PWD/../../fx3-open-gate-test}"
PY="${FX3_USB_PYTHON:-$KIT_DIR/macos/.venv/bin/python}"
if [ ! -x "$PY" ]; then
  echo "ERROR: Could not find fx3-open-gate-test macOS USB Python venv at: $PY"
  echo "Set FX3_KIT_DIR=/path/to/fx3-open-gate-test and retry."
  read -r -p "Press Return to close. "
  exit 1
fi
OUT="$PWD/out"
echo "=== FX3 7.02 Permanent Open-Gate Uninstaller (100% Stock Restore) ==="
echo "Make sure FX3 is in PHOTO mode and freshly plugged in via USB-C (Mass Storage)."
echo "macOS asks for your password: USB driver takeover needs admin rights."
echo ""
sudo /bin/bash -c 'trap : INT; out=$1; kit=$2; shift 2; FX3_KIT_DIR="$kit" "$@"; status=$?
  [ -d "$out" ] && chown -R "$SUDO_UID:$SUDO_GID" "$out"; exit $status' run "$OUT" "$KIT_DIR" "$PY" -I -B "$PWD/run_deploy.py" uninstall --go "$@"
status=$?
echo
read -r -p "Press Return to close. "
exit "$status"

#!/bin/bash
# FX3 7.02 Hibernation-Safe Permanent Open-Gate + 3:2 Playback Installer
# Installs /setting/opengated and overwrites ONLY /usr/bin/startBTCore.sh (503 bytes) IN-PLACE
# after passing a live 7-subsystem pre-flight self-check on your FX3. Zero Sony ELF binaries modified.
cd "$(dirname "$0")" || exit 1
KIT_DIR="${FX3_KIT_DIR:-$PWD/../../fx3-open-gate-test}"
PY="${FX3_USB_PYTHON:-$KIT_DIR/macos/.venv/bin/python}"
if [ ! -x "$PY" ]; then
  echo "ERROR: Could not find fx3-open-gate-test macOS USB Python venv at: $PY"
  echo "Set FX3_KIT_DIR=/path/to/fx3-open-gate-test (after running its macOS setup) and retry."
  read -r -p "Press Return to close. "
  exit 1
fi
OUT="$PWD/out"
echo "=== FX3 7.02 Permanent Open-Gate + 3:2 Playback Installer ==="
echo "1. Confirm your FX3 is running Firmware Ver. 7.02 ONLY, has a charged battery,"
echo "   is in PHOTO mode, and is freshly plugged in via USB-C (Mass Storage)."
echo "2. Do NOT unplug USB or pull the battery while this runs (~3 seconds)."
echo "3. macOS asks for your password: USB driver takeover needs admin rights."
echo ""
sudo /bin/bash -c 'trap : INT; out=$1; kit=$2; shift 2; FX3_KIT_DIR="$kit" "$@"; status=$?
  [ -d "$out" ] && chown -R "$SUDO_UID:$SUDO_GID" "$out"; exit $status' run "$OUT" "$KIT_DIR" "$PY" -I -B "$PWD/run_deploy.py" install --go "$@"
status=$?
echo
read -r -p "Press Return to close. "
exit "$status"

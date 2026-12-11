#!/bin/bash
# Read-only status & 598-site RAM audit for /setting/opengated on live FX3 7.02 (0 flash writes).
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
echo "=== FX3 7.02 Live opengated Status + 598-Site Audit (read-only, 0 writes) ==="
sudo /bin/bash -c 'trap : INT; out=$1; kit=$2; shift 2; FX3_KIT_DIR="$kit" "$@"; status=$?
  [ -d "$out" ] && chown -R "$SUDO_UID:$SUDO_GID" "$out"; exit $status' run "$OUT" "$KIT_DIR" "$PY" -I -B "$PWD/run_deploy.py" status --go "$@"
status=$?
echo
read -r -p "Press Return to close. "
exit "$status"

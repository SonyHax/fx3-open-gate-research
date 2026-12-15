#!/bin/bash
set -e
DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$DIR"
echo "=== Setting up FX3 Custom Firmware Suite (macOS) ==="
PY="$(command -v python3)"
[ -n "$PY" ] || { echo "ERROR: python3 not found (install via brew install python)."; read -p "Press Enter..."; exit 1; }
[ -d ".venv" ] || "$PY" -m venv .venv
.venv/bin/pip install --upgrade pip
.venv/bin/pip install pyusb libusb-package pycryptodomex
echo ""
echo "Running offline self-tests across all modules (no camera needed)..."
.venv/bin/python -I -B "$DIR/internal-raw/run_raw_rec.py" --selftest
.venv/bin/python -I -B "$DIR/permanent-suite/run_deploy.py" status --selftest
.venv/bin/python -I -B "$DIR/usb-ssd-standalone/run_usb_ssd_mount.py" --selftest
.venv/bin/python -I -B "$DIR/doom/run_doom.py" --selftest
echo ""
echo "All 4 module self-tests PASSED!"
echo "(Optional: to cross-compile C payloads from source, run: .venv/bin/pip install ziglang)"
read -p "Press Enter to close..."

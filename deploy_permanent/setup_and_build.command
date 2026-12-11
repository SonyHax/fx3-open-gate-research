#!/bin/bash
# One-click macOS/Linux setup + build + offline selftest for FX3 7.02 Permanent Open Gate.
# Prompts for your unpacked Sony FX3 7.02 folder if FX3_UNPACKED_DIR isn't set,
# clones ArcaneLantern/fx3-open-gate-test beside this repo if missing, creates .venv with ziglang,
# compiles opengated + guarded USB installers, and verifies all 3 offline simulated USB selftests.
set -euo pipefail
cd "$(dirname "$0")/.." || exit 1
REPO_DIR="$PWD"
KIT_DIR="${FX3_KIT_DIR:-$REPO_DIR/../fx3-open-gate-test}"

echo "=== FX3 7.02 Permanent Open Gate — Guided Setup & Build ==="
echo ""

# 1. Ensure sibling ArcaneLantern/fx3-open-gate-test exists
if [ ! -f "$KIT_DIR/windows/tools/camera_tests/CT6_memory_read_check/fx3_run.py" ]; then
  echo "Cloning ArcaneLantern/fx3-open-gate-test into: $KIT_DIR"
  git clone https://github.com/ArcaneLantern/fx3-open-gate-test.git "$KIT_DIR"
fi

# 2. Ensure unpacked Sony FX3 7.02 firmware directory is known
DEV_DIR="${FX3_UNPACKED_DIR:-}"
if [ -z "$DEV_DIR" ] && [ -f "$REPO_DIR/unpacked/firmware.tar_unpacked/0700_part_image/dev/nflasha15_unpacked/bin/startBTCore.sh" ]; then
  DEV_DIR="$REPO_DIR/unpacked/firmware.tar_unpacked/0700_part_image/dev"
fi
while [ -z "$DEV_DIR" ] || [ ! -f "$DEV_DIR/nflasha15_unpacked/bin/startBTCore.sh" ]; do
  echo "Drag and drop your unpacked FX3 7.02 '0700_part_image/dev' folder here (the folder containing nflasha15_unpacked), then press Return:"
  read -r RAW_PATH
  # Strip quotes and trailing whitespace from macOS Finder drag-and-drop
  DEV_DIR="$(echo "$RAW_PATH" | sed -e "s/^['\"]//" -e "s/['\"]$//" -e 's/\\ / /g' -e 's/[[:space:]]*$//')"
  if [ -f "$DEV_DIR/firmware.tar_unpacked/0700_part_image/dev/nflasha15_unpacked/bin/startBTCore.sh" ]; then
    DEV_DIR="$DEV_DIR/firmware.tar_unpacked/0700_part_image/dev"
  elif [ -f "$DEV_DIR/0700_part_image/dev/nflasha15_unpacked/bin/startBTCore.sh" ]; then
    DEV_DIR="$DEV_DIR/0700_part_image/dev"
  fi
  if [ ! -f "$DEV_DIR/nflasha15_unpacked/bin/startBTCore.sh" ]; then
    echo "  Could not find nflasha15_unpacked/bin/startBTCore.sh inside: $DEV_DIR"
    echo "  (Unpack Sony's FX3 7.02 BODYDATA.DAT with fwtool.py first.)"
    echo ""
  fi
done
echo "Using unpacked FX3 7.02 firmware: $DEV_DIR"

# 3. Create build venv with ziglang if needed
if [ ! -x "$REPO_DIR/.venv/bin/python" ]; then
  echo "Creating local Python venv and installing ziglang..."
  python3 -m venv "$REPO_DIR/.venv"
fi
if ! "$REPO_DIR/.venv/bin/python" -c "import ziglang" 2>/dev/null; then
  "$REPO_DIR/.venv/bin/pip" install --upgrade pip ziglang
fi

# 4. Build opengated + guarded USB installers + verify SHA-256s
export FX3_UNPACKED_DIR="$DEV_DIR"
export FX3_KIT_DIR="$KIT_DIR"
echo ""
echo "Building /setting/opengated and guarded USB installers..."
"$REPO_DIR/.venv/bin/python" "$REPO_DIR/deploy_permanent/build_deploy.py"

# 5. Run offline simulated FX3 USB selftests if fx3-open-gate-test macOS venv is set up
USB_PY="${FX3_USB_PYTHON:-$KIT_DIR/macos/.venv/bin/python}"
if [ -x "$USB_PY" ]; then
  echo ""
  echo "Running offline simulated FX3 USB safety selftests..."
  "$USB_PY" -I -B "$REPO_DIR/deploy_permanent/run_deploy.py" install --selftest
  "$USB_PY" -I -B "$REPO_DIR/deploy_permanent/run_deploy.py" uninstall --selftest
  "$USB_PY" -I -B "$REPO_DIR/deploy_permanent/run_deploy.py" status --selftest
  echo ""
  echo "ALL BUILT AND VERIFIED! Next: put FX3 in Photo mode, plug in USB-C, and double-click deploy_permanent/install_permanent.command"
else
  echo ""
  echo "Build succeeded! Next, run the macOS/Windows USB setup inside $KIT_DIR once (so its USB Python venv exists), then double-click deploy_permanent/install_permanent.command."
fi

echo ""
read -r -p "Press Return to close. "

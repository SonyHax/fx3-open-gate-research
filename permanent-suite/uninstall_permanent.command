#!/bin/bash
set -e
DIR="$(cd "$(dirname "$0")" && pwd)"
PY="$DIR/../.venv/bin/python"
[ -x "$PY" ] || { echo "Run SETUP_MAC.command in the repo root first!"; read -p "Press Enter..."; exit 1; }
"$PY" -I -B "$DIR/run_deploy.py" uninstall --go
read -p "Done. Press Enter to close..."

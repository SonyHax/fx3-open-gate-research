#!/bin/bash
set -e
DIR="$(cd "$(dirname "$0")" && pwd)"
python3 "$DIR/extract_pool_dng.py" "$@"
read -p "Press Enter to close..."

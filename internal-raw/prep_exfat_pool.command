#!/bin/bash
# Create a huge contiguous exFAT RAW_POOL.FX3 on your CFexpress Type A card (NO 4GB FAT32 limit!).
# Format your CFexpress card as exFAT first (either in FX3 Format menu or macOS Disk Utility).
set -euo pipefail

echo "=== FX3 v3.0 exFAT Multi-Clip RAW Pool Creator ==="
VOL=""
for cand in "/Volumes/CF" "/Volumes/Untitled" "/Volumes/SONY"; do
  if [ -d "$cand" ]; then
    VOL="$cand"
    break
  fi
done

if [ -z "$VOL" ]; then
  echo "Mounted volumes:"
  ls -1 /Volumes
  read -r -p "Enter your CFexpress volume name (exactly as listed above): " VNAME
  VOL="/Volumes/$VNAME"
fi

if [ ! -d "$VOL" ]; then
  echo "ERROR: $VOL not found."
  read -r -p "Press Return to close. "
  exit 1
fi

FS=$(diskutil info "$VOL" | awk -F: '/File System Personality/ {gsub(/^[ \t]+/,"",$2); print $2}')
AVAIL_GB=$(df -g "$VOL" | awk 'NR==2 {print $4}')
echo "Found: $VOL  (Filesystem: $FS, Free: ${AVAIL_GB} GB)"

if [[ "$FS" != *ExFAT* && "$FS" != *exFAT* ]]; then
  echo "WARNING: $VOL is '$FS', not ExFAT!"
  echo "Format this card as ExFAT first (in FX3 Format menu or Disk Utility), then re-run this script."
  read -r -p "Press Return to close. "
  exit 1
fi

DEFAULT_GB=$(( AVAIL_GB > 125 ? 120 : (AVAIL_GB - 5) ))
if [ "$DEFAULT_GB" -lt 1 ]; then DEFAULT_GB=1; fi
read -r -p "Pool size in GB [default ${DEFAULT_GB} GB (~$((DEFAULT_GB * 2))s @ 4.2K 24p 16-bit RAW)]: " POOL_GB
POOL_GB="${POOL_GB:-$DEFAULT_GB}"

mkdir -p "$VOL/FX3_RAW"
POOL="$VOL/FX3_RAW/RAW_POOL.FX3"
rm -f "$POOL"
echo "Allocating contiguous ${POOL_GB} GB $POOL (committing ValidDataLength == DataLength for macOS exFAT readback)..."
mkfile -n "${POOL_GB}g" "$POOL"
python3 - "$POOL" "$POOL_GB" <<'PY'
import sys
p, gb = sys.argv[1], int(sys.argv[2])
sz = gb * 1073741824
with open(p, "r+b") as f:
    f.seek(0)
    f.write(b"\x00" * 65536)
    f.seek(sz - 4096)
    f.write(b"\x00" * 4096)
PY
sync
ls -lh "$POOL"
echo "DONE! Eject $VOL, put in FX3 Slot 2, and shoot unlimited multi-clip 23.976p 4.2K 16-bit Linear RAW!"
read -r -p "Press Return to close. "

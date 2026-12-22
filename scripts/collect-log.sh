#!/bin/bash
set -u
TOP=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
DEST=${1:-$TOP/logs}
mkdir -p -- "$DEST" || exit 1
OUT=$(mktemp -d "$DEST/HwsCapturePro-diagnostic-$(date +%Y%m%d-%H%M%S).XXXXXX") || exit 1
bash "$TOP/src/rmmod.sh" --diagnose > "$OUT/media-handles.log" 2>&1 || true
bash "$TOP/scripts/check-environment.sh" > "$OUT/environment.log" 2>&1
# Do not clear the kernel ring, change source EDID, or write MCU configuration.
dmesg > "$OUT/dmesg.log" 2>&1 || printf '[HWS] dmesg unavailable; run collection with sudo.\n'
if command -v fuser >/dev/null; then fuser -v /dev/video* /dev/snd/* > "$OUT/handles.log" 2>&1 || true;fi
if command -v v4l2-ctl >/dev/null && command -v timeout >/dev/null; then
 timeout 10s v4l2-ctl --list-devices > "$OUT/video-devices.log" 2>&1 || true
 for file in /sys/class/video4linux/video*/name; do
  [[ -r $file && $(cat "$file") == 'UHD Video '* ]] || continue
  node=$(basename "$(dirname "$file")")
  timeout 10s v4l2-ctl -d "/dev/$node" --all --list-formats-ext > "$OUT/$node.log" 2>&1 || true
 done
fi
printf '[HWS] Diagnostic files saved: %s\n' "$OUT"
printf '[HWS] Review logs before sharing; they may contain host/device identifiers.\n'

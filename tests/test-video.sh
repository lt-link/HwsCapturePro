#!/bin/bash
set -euo pipefail
DEV=${1:-/dev/video0};FMT=${2:-YUYV};WIDTH=${3:-1920};HEIGHT=${4:-1080};FPS=${5:-60};COUNT=${6:-120}
[[ $DEV =~ ^/dev/video[0-9]+$ ]] || { echo '[HWS] Invalid video node';exit 2; }
[[ $FMT =~ ^(YUYV|NV12|RGB3|BGR3|XR24|Y210|P010)$ ]] || { echo '[HWS] Formats: YUYV NV12 RGB3 BGR3 XR24 Y210 P010';exit 2; }
for n in "$WIDTH" "$HEIGHT" "$FPS" "$COUNT"; do [[ $n =~ ^[1-9][0-9]*$ ]] || exit 2;done
command -v v4l2-ctl >/dev/null;command -v timeout >/dev/null
printf '[HWS] Video test %s %s %sx%s @%s count=%s\n' "$DEV" "$FMT" "$WIDTH" "$HEIGHT" "$FPS" "$COUNT"
printf '[HWS] Check negotiated format below; unsupported requests may fall back.\n'
exec timeout --foreground 30s v4l2-ctl -d "$DEV" --set-fmt-video="width=$WIDTH,height=$HEIGHT,pixelformat=$FMT" --set-parm="$FPS" --get-fmt-video --stream-mmap=4 --stream-count="$COUNT" --stream-to=/dev/null


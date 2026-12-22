#!/bin/bash
set -euo pipefail
DEV=${1:-/dev/video0};FMT=${2:-yuyv422};SIZE=${3:-1920x1080};FPS=${4:-60}
[[ $DEV =~ ^/dev/video[0-9]+$ ]] || exit 2
[[ $FMT =~ ^(yuyv422|nv12|rgb24|bgr24)$ ]] || exit 2
[[ $SIZE =~ ^[1-9][0-9]*x[1-9][0-9]*$ && $FPS =~ ^[1-9][0-9]*$ ]] || exit 2
command -v ffplay >/dev/null || { echo '[HWS] Install ffmpeg for ffplay.';exit 1; }
exec ffplay -f v4l2 -input_format "$FMT" -video_size "$SIZE" -framerate "$FPS" "$DEV"

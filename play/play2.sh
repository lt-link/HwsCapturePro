#!/bin/bash
# GStreamer alternative, equivalent to the reference play2 entry.
set -euo pipefail
DEV=${1:-/dev/video0};FMT=${2:-YUY2}
[[ $DEV =~ ^/dev/video[0-9]+$ && $FMT =~ ^(YUY2|NV12|RGB|BGR)$ ]] || exit 2
command -v gst-launch-1.0 >/dev/null || { echo '[HWS] Install GStreamer tools/plugins.';exit 1; }
exec gst-launch-1.0 -v v4l2src device="$DEV" ! "video/x-raw,format=$FMT,width=1920,height=1080,framerate=60/1" ! queue ! videoconvert ! autovideosink

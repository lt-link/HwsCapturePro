#!/bin/bash
set -uo pipefail
TOP=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
DEV=${1:-/dev/video0};FMT_A=${2:-YUYV};FMT_B=${3:-NV12}
LOGDIR=$TOP/logs/multiapp-$(date +%Y%m%d-%H%M%S)-$$
mkdir -p "$LOGDIR" || exit 1
# Independent v4l2-ctl processes, not two aliases of one shared queue.
bash "$TOP/tests/test-video.sh" "$DEV" "$FMT_A" 1920 1080 60 600 > "$LOGDIR/A.log" 2>&1 & A=$!
cleanup() { kill "$A" 2>/dev/null || true; [[ -n ${B:-} ]] && kill "$B" 2>/dev/null || true; }
trap cleanup EXIT
sleep 2
bash "$TOP/tests/test-video.sh" "$DEV" "$FMT_B" 1920 1080 60 120 > "$LOGDIR/B.log" 2>&1 & B=$!
wait "$B";RB=$?
# A should continue after B closes; its longer capture is not killed on success.
wait "$A";RA=$?
trap - EXIT
printf '[HWS] A=%s B=%s logs=%s\n' "$RA" "$RB" "$LOGDIR"
(( RA==0 && RB==0 ))

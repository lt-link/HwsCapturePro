#!/bin/bash
set -euo pipefail
DEVICE=${1:?Usage: bash tests/test-audio.sh PCM [output.wav]};OUT=${2:-audio-test.wav}
[[ $DEVICE =~ ^hw:[0-9]+,0$ || $DEVICE =~ ^(front|hw|plughw):CARD=[[:alnum:]_-]+,DEV=0$ ]] || { echo '[HWS] Use hw:1,0 or front:CARD=HWSA200002f00,DEV=0 with your own card ID from arecord -L';exit 2; }
[[ ! -e $OUT ]] || { echo '[HWS] Output exists; select a new filename.';exit 2; }
command -v arecord >/dev/null;command -v timeout >/dev/null
printf '[HWS] Audio test %s -> %s, PCM16 stereo 48000Hz,10s\n' "$DEVICE" "$OUT"
timeout --foreground 20s arecord -D "$DEVICE" -f S16_LE -r 48000 -c 2 --period-size=1024 --buffer-size=8192 -d 10 "$OUT"
printf '[HWS] Recording completed; listen with: aplay "%s"\n' "$OUT"

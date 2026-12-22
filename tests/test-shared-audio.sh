#!/bin/bash
# Overlapping direct readers with different period sizes. Do not save PCM.
source "$(dirname -- "${BASH_SOURCE[0]}")/../scripts/common.sh"
source "$TOP/scripts/devices.sh"
need arecord
need timeout
readers=2
if [[ ${1:-} == --eight ]];then readers=8;shift;fi
[[ $# -le 1 ]] || die 'Usage: bash test.sh shared-audio [--eight] [hw:N,0]'
mapfile -t nodes < <(audio_nodes)
(( ${#nodes[@]} )) || die 'No HwsCapturePro card found.'
DEVICE=${1:-${nodes[0]}}
printf '%s\n' "${nodes[@]}" | grep -Fxq -- "$DEVICE" || die 'Select a PCM from bash test.sh list.'
id=${DEVICE#hw:}; id=${id%,0}
[[ -d /proc/asound/card$id/pcm0c/sub7 ]] || die 'Driver does not expose eight substreams.'
record() {
 local seconds=$1 period=$2 bytes start elapsed
 start=$(date +%s%N)
 bytes=$(timeout -k 2s 15s arecord -q -D "$DEVICE" -t raw -f S16_LE -c 2 -r 48000 \
  --period-size="$period" --buffer-size="$((period*8))" -d "$seconds" | wc -c) || return 1
 log "$DEVICE period=$period received $bytes bytes"
 elapsed=$(( ($(date +%s%N)-start)/1000000 ))
 (( bytes == 192000 * seconds && elapsed >= seconds*900 && elapsed <= seconds*1000+2000 ))
}
log "Checking $readers readers of $DEVICE (8 s and 4 s). Other clients count toward the limit of eight."
record 8 1024 & first=$!
sleep 1
pids=()
for ((i=1;i<readers;i++));do
 record 4 "$((i%2 ? 2048 : 512))" & pids+=("$!")
done
sleep 1
active=0
for status in /proc/asound/card"$id"/pcm0c/sub*/status; do
 if grep -q '^state:[[:space:]]*RUNNING' "$status"; then ((++active)); fi
done
ok=1
for pid in "${pids[@]}"; do wait "$pid" || ok=0;done
kill -0 "$first" 2>/dev/null || ok=0
wait "$first" || ok=0
(( ok && active >= readers )) || die "Shared capture failed (running substreams: $active)"
log "PASS: concurrent reads and independent stop. This test does not check sound level."

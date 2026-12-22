#!/bin/bash
source "$(dirname -- "${BASH_SOURCE[0]}")/../scripts/common.sh"
source "$TOP/scripts/devices.sh"
[[ $# == 0 || ( $# == 1 && $1 == --capture ) ]] || die 'Usage: bash test.sh front [--capture]'
need arecord
need timeout
export LC_ALL=C
mapfile -t nodes < <(audio_nodes)
(( ${#nodes[@]} )) || die 'No HwsCapturePro capture PCM found. Check arecord -l and bash test.sh list.'
listing=$(timeout -k 2s 10s arecord -L) || die 'Cannot enumerate ALSA capture devices'
rc=0
for pcm in "${nodes[@]}"; do
 n=${pcm#hw:}; n=${n%,0}
 id=$(cat "/sys/class/sound/card$n/id") || die "Card $n disconnected"
 name="front:CARD=$id,DEV=0"
 found=1
 if ! grep -Fxq -- "$name" <<< "$listing"; then
  if grep -Fxq -- "front:CARD=$id" <<< "$listing"; then name="front:CARD=$id"
  else
   log "MISSING $pcm $name. Check the ALSA profile and device permissions."
   rc=1
   found=0
   [[ ${1:-} == --capture ]] || continue
  fi
 fi
 (( found )) && log "FOUND $pcm $name"
 if [[ ${1:-} == --capture ]]; then
  # Test both the profile and direct card lookup in fresh ALSA clients.
  # Keep both results even if the first lookup failed during a replug.
  for target in "$name" "hw:CARD=$id,DEV=0" "plughw:CARD=$id,DEV=0"; do
   if bytes=$(timeout -k 2s 8s arecord -q -D "$target" -t raw -f S16_LE -r 48000 -c 2 --period-size=1024 --buffer-size=8192 -d 2 | wc -c) &&
      (( bytes == 384000 )); then
    log "CAPTURE OK $target ($bytes bytes)"
   else
    log "CAPTURE FAILED $target. Check permissions, card presence and competing clients."
    rc=1
   fi
  done
 fi
done
exit "$rc"

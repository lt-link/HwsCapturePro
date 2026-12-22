#!/bin/bash
set -euo pipefail
source "$(dirname -- "$0")/scripts/common.sh"
source "$TOP/scripts/devices.sh"
cmd=${1:-help}
if (( $# )); then shift;fi
case $cmd in
 list)
  while read -r node; do
   path=/sys/class/video4linux/${node##*/}
   pci=$(hws_parent "$path") || continue
   printf '%s  %s  %s\n' "${pci##*/}" "$node" "$(cat "$path/name")"
  done < <(video_nodes)
  while read -r pcm; do
   n=${pcm#hw:}; n=${n%,0}
   path=/sys/class/sound/card$n
   pci=$(hws_parent "$path") || continue
   printf '%s  %s  front:CARD=%s,DEV=0  %s\n' "${pci##*/}" "$pcm" "$(cat "$path/id")" "$(sed -n 's/^name: //p' /proc/asound/card"$n"/pcm0c/info)"
  done < <(audio_nodes)
  ;;
 camera|front|shared-audio|audio|video|multiapp) exec bash "$TOP/tests/test-$cmd.sh" "$@";;
 *) echo 'Usage: bash test.sh list | camera | front [--capture] | shared-audio [--eight] [hw:N,0] | audio PCM [file.wav] | video [node] | multiapp [node]'
    [[ $cmd == help ]] || exit 2;;
esac

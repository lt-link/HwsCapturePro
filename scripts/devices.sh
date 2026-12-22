#!/bin/bash
# Find the parent PCI device; ALSA and V4L2 have different sysfs layouts.
hws_parent() {
 local path
 path=$(readlink -e -- "$1") || return 1
 while [[ $path == /sys/devices/* ]]; do
  if [[ -r $path/vendor && -r $path/device && -L $path/driver/module &&
        $(readlink -f "$path/driver/module") == /sys/module/HwsCapturePro ]]; then
   printf '%s\n' "$path"
   return 0
  fi
  path=${path%/*}
 done
 return 1
}
video_nodes() {
 local node
 for node in /sys/class/video4linux/video[0-9]*; do
  if [[ -c /dev/${node##*/} ]] && hws_parent "$node" >/dev/null; then
   printf '/dev/%s\n' "${node##*/}"
  fi
 done
}
audio_nodes() {
 local card id
 for card in /sys/class/sound/card[0-9]*; do
  id=${card##*card}
  if [[ -c /dev/snd/pcmC${id}D0c ]] && hws_parent "$card" >/dev/null; then
   printf 'hw:%s,0\n' "$id"
  fi
 done
}

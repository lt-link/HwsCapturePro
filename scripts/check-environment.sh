#!/bin/bash
set -u
printf '[HWS] OS / kernel / architecture\n'
cat /etc/os-release 2>/dev/null
uname -a
printf '\n[HWS] Tools\n'
for tool in gcc make dkms modprobe modinfo depmod mokutil lspci v4l2-ctl arecord timeout ffplay gst-launch-1.0; do
 command -v "$tool" || printf '[HWS] Missing: %s\n' "$tool"
done
printf '\n[HWS] Kernel build directory\n'
ls -ld "/lib/modules/$(uname -r)/build" 2>/dev/null || true
printf '\n[HWS] PCI devices\n'
if command -v lspci >/dev/null; then lspci -nnk -d 1f33: || true;fi
printf '\n[HWS] Module on disk and loaded\n'
if [[ -r /sys/module/HwsCapturePro/parameters/fixed_fps ]]; then
 printf 'fixed_fps (N=variable, Y=fixed)='
 cat /sys/module/HwsCapturePro/parameters/fixed_fps
fi
modinfo HwsCapturePro 2>/dev/null || true
cat /sys/module/HwsCapturePro/version 2>/dev/null || true
if command -v dkms >/dev/null; then dkms status -m HwsCapturePro || true;fi
if command -v mokutil >/dev/null; then mokutil --sb-state || true;fi
printf '\n[HWS] Video nodes\n'
for file in /sys/class/video4linux/video*/name; do [[ -r $file ]] && printf '%s: %s\n' "$file" "$(cat "$file")";done
printf '\n[HWS] ALSA cards and OBS input names\n'
cat /proc/asound/cards 2>/dev/null || true
if command -v arecord >/dev/null; then
 arecord -l || true
 arecord -L || true
 bash "$(dirname -- "$0")/hws-alsa.sh" --check || true
fi
exit 0

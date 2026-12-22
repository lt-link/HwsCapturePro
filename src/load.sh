#!/bin/sh
# Load HwsCapturePro kernel dependencies. Run on the Linux host: sudo sh ./load.sh
# This script does not compile, unload, install or insert HwsCapturePro.ko.
set -eu

if [ "$(id -u)" -ne 0 ]; then
    echo "Run as root: sudo sh ./load.sh" >&2
    exit 1
fi

# ALSA HDMI/LineIn PCM capture dependencies.
modprobe snd
modprobe snd-pcm

# V4L2 / VB2 vmalloc capture queue dependencies.
modprobe videodev
modprobe videobuf2-common
modprobe videobuf2-vmalloc
modprobe videobuf2-v4l2

printf '%s\n' 'HwsCapturePro dependencies loaded. Load HwsCapturePro.ko separately after a successful build.'

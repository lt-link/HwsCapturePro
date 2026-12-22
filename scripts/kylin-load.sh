#!/bin/bash
# Managed by HwsCapturePro kylin installer
set -euo pipefail
KVER=$(uname -r)
[[ $KVER =~ ^[a-zA-Z0-9._+-]+$ ]] || exit 1
KO=/opt/HwsCapturePro/ko/$KVER/HwsCapturePro.ko
[[ -f $KO ]] || { echo "[HWS] Missing Kylin module for kernel $KVER. Run setup.sh and select Repair / Kylin." >&2;exit 1; }
# Direct insmod bypasses modprobe.d. Parse only the installer option.
conf=/etc/modprobe.d/HwsCapturePro-fps.conf
fps=0
if [[ -f $conf ]]; then
 fps=$(sed -n 's/^options HwsCapturePro fixed_fps=\([01]\)$/\1/p' "$conf")
 [[ $fps == 0 || $fps == 1 ]] || { echo "[HWS] Invalid $conf" >&2;exit 1; }
fi
expected=N
if [[ $fps == 1 ]]; then expected=Y;fi
if [[ ! -d /sys/module/HwsCapturePro ]]; then
 for dep in snd snd_pcm videodev videobuf2_common videobuf2_vmalloc videobuf2_v4l2; do
  modprobe "$dep" || { echo "[HWS] Cannot load dependency: $dep" >&2;exit 1; }
 done
 insmod "$KO" "fixed_fps=$fps"
fi
[[ $(cat /sys/module/HwsCapturePro/parameters/fixed_fps) == "$expected" ]] || {
 echo "[HWS] Loaded frame rate mode mismatch" >&2;exit 1;
}

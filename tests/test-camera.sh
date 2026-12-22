#!/bin/bash
# Inspect the logged-in desktop session. No streaming, installs or service changes.
set -u
if (( EUID == 0 )); then
 echo 'Run bash test.sh camera from the desktop user terminal without sudo.' >&2
 exit 2
fi
TOP=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
source "$TOP/scripts/devices.sh"
export LC_ALL=C
probe() {
 if ! command -v "$1" >/dev/null; then echo "$1 unavailable"; return 127; fi
 timeout -k 2s 8s "$@"
}
echo "Kernel $(uname -r) / HwsCapturePro $(cat /sys/module/HwsCapturePro/version 2>/dev/null || echo unloaded)"
echo '--- Desktop services before probing ---'
for service in pipewire pipewire-pulse wireplumber xdg-desktop-portal; do
 printf '%s: ' "$service"
 probe systemctl --user is-active "$service.service"
done
while read -r node; do
 probe udevadm info -q property -n "$node" | grep -E '^(ID_ID|ID_PATH|ID_V4L_PRODUCT|ID_MODEL_FROM_DATABASE|ID_V4L_CAPABILITIES)='
 probe v4l2-ctl -d "$node" --info
done < <(video_nodes)
echo '--- HwsCapturePro desktop rules and ALSA cards ---'
probe wireplumber --version
probe pipewire --version
ls -l /etc/udev/rules.d/89-HwsCapturePro-media.rules
while read -r pcm; do
 card=${pcm#hw:}; card=${card%,0}
 path="/sys/class/sound/card$card"
 echo "$pcm id=$(cat "$path/id")"
 probe udevadm info -q property -p "$path" |
  grep -E '^(DRIVER|ID_ID|ID_PATH|ID_MODEL_FROM_DATABASE|PULSE_NAME|SOUND_FORM_FACTOR|SOUND_INITIALIZED)='
done < <(audio_nodes)
echo '--- PulseAudio server and source names ---'
if command -v pactl >/dev/null; then
 probe pactl info | grep -E '^Server (Name|Version):'
 probe pactl list sources | grep -E '^(Source #|[[:space:]]+(Name:|Description:|alsa.card_name =|device.bus_path =|node.name =))'
else
 echo 'pactl unavailable'
fi
echo '--- HwsCapturePro V4L2 devices ---'
mapfile -t nodes < <(video_nodes)
if (( ! ${#nodes[@]} )); then echo 'No /dev/video* bound to HwsCapturePro.'; fi
for node in "${nodes[@]}"; do
 name=${node##*/}
 echo "$node $(cat "/sys/class/video4linux/$name/name")"
 ls -l "$node"
 if [[ ! -r $node || ! -w $node ]]; then echo 'No read/write access for this user'; fi
 probe udevadm info -q property -n "$node" | grep -E '^(ID_V4L_|ID_ID=|ID_MODEL_FROM_DATABASE=|ID_PATH=|TAGS=|CURRENT_TAGS=)'
 probe v4l2-ctl -d "$node" -D --list-formats --get-fmt-video || echo 'V4L2 query failed'
done
echo '--- PipeWire devices and sources ---'
if command -v pw-dump >/dev/null && command -v python3 >/dev/null; then
 if snapshot=$(probe pw-dump); then
  python3 -c '
import json,sys
try:
    data=json.load(sys.stdin)
except json.JSONDecodeError:
    sys.exit("pw-dump returned empty or invalid JSON")
if not isinstance(data, list):
    sys.exit("Unexpected pw-dump output")
count=0
for obj in data:
    p=(obj.get("info") or {}).get("props") or {}
    kind=str(p.get("media.class",""))
    if kind in ("Audio/Device","Video/Device"):
        print("device",obj["id"],*(str(p.get(k,"-")) for k in ("device.name","device.description","device.bus-id","device.bus-path","device.api")))
    if kind.startswith("Audio/Source"):
        print("audio",obj["id"],*(str(p.get(k,"-")) for k in ("device.id","node.name","node.description","api.alsa.path","alsa.card_name")))
    if kind.startswith("Video/Source") or p.get("api.v4l2.path"):
        count+=1
        print(obj["id"], *(str(p.get(k,"-")) for k in ("media.class","device.id","node.name","node.description","api.v4l2.path","api.v4l2.cap.card","api.v4l2.cap.bus_info")))
if not count: print("No video sources visible to this PipeWire client")
' <<< "$snapshot"
  unset snapshot
 else
  echo 'PipeWire query failed. Check the desktop session with systemctl --user status pipewire wireplumber'
 fi
else
 probe wpctl status
fi
echo '--- Actual PipeWire links and default route ---'
probe wpctl status
probe pw-link -l
probe pw-metadata -n default 2>/dev/null || true
echo '--- Portal camera presence (any camera) ---'
probe gdbus call --session --dest org.freedesktop.portal.Desktop \
 --object-path /org/freedesktop/portal/desktop --method org.freedesktop.DBus.Properties.Get \
 org.freedesktop.portal.Camera IsCameraPresent || echo 'Camera portal query unavailable'
echo '--- Camera privacy switch (true blocks camera access) ---'
probe gsettings get org.gnome.desktop.privacy disable-camera
echo '--- User video handles, including old nodes ---'
for dir in /proc/[0-9]*; do
 [[ -O $dir ]] || continue
 find "$dir/fd" -maxdepth 1 -type l -lname '/dev/video[0-9]*' -printf '%p %l\n' 2>/dev/null |
 while read -r fd path; do
  echo "$(cat "$dir/comm" 2>/dev/null) $fd $path"
 done
done
echo '--- Recent camera session messages ---'
probe journalctl --user -b --since '10 minutes ago' --no-pager -o cat |
 grep -Ei 'snapshot|camera|v4l2|/dev/video|HwsCapturePro|HWSA|HWSL|UHD Video|duplicate' | tail -n 35
exit 0

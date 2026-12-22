#!/bin/sh
# Unload HwsCapturePro safely. Usage: sudo sh ./rmmod.sh [--reload|--diagnose]
# --reload additionally loads HwsCapturePro.ko beside this script.
# Never force-unload or terminate applications. Keep this file LF / UTF-8 no BOM.
set -u
MODULE=HwsCapturePro
reload=0
# A fixed set of unit names, in restore order. Never replay user-provided names.
desktop_units='pipewire.socket pipewire.service pipewire-pulse.socket pipewire-pulse.service wireplumber.service pulseaudio.socket pulseaudio.service'
active_units=
restore_units=
paused_stack=0
session_user=${SUDO_USER:-}
session_uid=${SUDO_UID:-}
log() { printf '[%s] %s\n' "$MODULE" "$*"; }
case "${1:-}" in
 '') ;;
 --reload) reload=1 ;;
 --diagnose) reload=2 ;;
 # Internal migration only. Neither legacy name can be used for reload.
 --legacy-capture) MODULE=hwscapture ;;
 --legacy-pro) MODULE=hwscapturepro ;;
 *) log 'Usage: sudo sh ./rmmod.sh [--reload|--diagnose]'; exit 2 ;;
esac
if [ "$#" -gt 1 ]; then log 'Too many arguments.'; exit 2; fi
if [ "$(id -u)" -ne 0 ]; then
 log 'Root permission required. Run: sudo sh ./rmmod.sh'; exit 1
fi
script_dir=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd) || exit 1
if [ "$reload" -eq 1 ] && [ ! -f "$script_dir/$MODULE.ko" ]; then
 log "Module file missing: $script_dir/$MODULE.ko"; exit 1
fi
fps=0
conf=/etc/modprobe.d/HwsCapturePro-fps.conf
if [ "$reload" -eq 1 ] && [ -f "$conf" ]; then
 fps=$(sed -n 's/^options HwsCapturePro fixed_fps=\([01]\)$/\1/p' "$conf") || exit 1
 case "$fps" in 0|1) ;; *) log "Invalid $conf"; exit 1;; esac
fi
user_command() {
 runuser -u "$session_user" -- env XDG_RUNTIME_DIR="/run/user/$session_uid" \
  DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$session_uid/bus" "$@"
}
user_systemctl() {
 user_command systemctl --user "$@"
}
diagnostics() {
 log 'Current module references:'
 if [ -r "/sys/module/$MODULE/refcnt" ]; then
  printf '[%s] refcnt=' "$MODULE"; cat "/sys/module/$MODULE/refcnt"
 else log 'Module is not loaded.'; fi
 if [ -r "/sys/module/$MODULE/version" ]; then
  printf '[%s] Loaded version=' "$MODULE"; cat "/sys/module/$MODULE/version"
 fi
 log 'Video/audio handles across all drivers (including deleted nodes):'
 # fuser on the live path misses the old inode after unplug/replug.
 if command -v find >/dev/null 2>&1; then
  find /proc/[0-9]*/fd -maxdepth 1 -type l \
   \( -lname '/dev/video[0-9]*' -o -lname '/dev/snd/*' \) \
   -printf '%p %l\n' 2>/dev/null |
  while read -r path target; do
   pid=${path#/proc/}; pid=${pid%%/*}
   name=$(cat "/proc/$pid/comm" 2>/dev/null) || continue
   log "pid=$pid comm=$name fd=${path##*/} target=$target"
  done
 fi
 # mmap can retain a device file after the application closes its fd.
 log 'Remaining video/audio mappings (including closed file descriptors):'
 grep -HE '/dev/(video[0-9]+|snd/[^ ]+)( |$)' /proc/[0-9]*/maps 2>/dev/null |
 awk '{
  split($1, p, "/"); key=p[3] " " $6 " " $7
  if (!seen[key]++) print "[HwsCapturePro] pid=" p[3], "mapping=" $6, $7
 }'
}
# Record the whole session before stopping anything. Inactive or missing
# optional units (e.g. pipewire-pulse on some desktops) must not be started.
snapshot_session() {
 for unit in $desktop_units; do
  state=$(user_systemctl is-active "$unit" 2>/dev/null) || :
  case "$state" in
   active) active_units="$active_units $unit" ;;
   inactive|failed|unknown) ;;
   *) log "Cannot snapshot $unit (state=$state); skipping desktop changes."; return 1 ;;
  esac
 done
 log "Desktop user=$session_user active units:$active_units"
}
was_active() {
 case " $active_units " in
  *" $1 "*) return 0 ;;
  *) return 1 ;;
 esac
}
# Match live nodes to this driver. An unplugged node has no reliable
# sysfs owner left, so only consider it after an actual busy unload.
capture_node() {
 case "$1" in
  /dev/video[0-9]*" (deleted)"|/dev/snd/controlC[0-9]*" (deleted)"|/dev/snd/pcmC[0-9]*" (deleted)") return 0 ;;
  /dev/video[0-9]*) class=video4linux ;;
  /dev/snd/controlC[0-9]*|/dev/snd/pcmC[0-9]*) class=sound ;;
  *) return 1 ;;
 esac
 path=$(readlink -e "/sys/class/$class/${1##*/}") || return 1
 while [ "${path#/sys/devices/}" != "$path" ]; do
  if [ -L "$path/driver/module" ] &&
     [ "$(readlink -f "$path/driver/module")" = "/sys/module/$MODULE" ]; then
   return 0
  fi
  path=${path%/*}
 done
 return 1
}
server_busy() {
 was_active "$1" || return 1
 refs=$(cat "/sys/module/$MODULE/refcnt" 2>/dev/null) || return 1
 case "$refs" in ''|0|*[!0-9]*) return 1 ;; esac
 pw_pid=$(user_systemctl show -p MainPID --value "$1" 2>/dev/null) || return 1
 case "$pw_pid" in ''|0|*[!0-9]*) return 1 ;; esac
 [ "$(stat -c %u "/proc/$pw_pid" 2>/dev/null)" = "$session_uid" ] || return 1
 # Include mappings surviving close(fd). Do not match /dev/snd/seq.
 {
  find "/proc/$pw_pid/fd" -maxdepth 1 -type l \
   \( -lname '/dev/video[0-9]*' -o -lname '/dev/snd/*' \) -printf '%l\n' 2>/dev/null
  awk '$6 ~ /^\/dev\/(video[0-9]+|snd\/)/ {print $6 ($7=="(deleted)" ? " (deleted)" : "")}' \
   "/proc/$pw_pid/maps" 2>/dev/null
 } | (
  while IFS= read -r node; do
   if capture_node "$node"; then
    log "Media server pid=$pw_pid still holds $node (module refs=$refs)."
    exit 0
   fi
  done
  exit 1
 )
}
# WirePlumber can exit before PipeWire drops its last client. Allow a
# short grace period only if the module is still referenced.
wait_for_release() {
 remaining=10
 while [ "$remaining" -gt 0 ]; do
  refs=$(cat "/sys/module/$MODULE/refcnt" 2>/dev/null) || return 0
  [ "$refs" != 0 ] || return 0
  sleep 0.1
  remaining=$((remaining - 1))
 done
}
pause_server() {
 # Stop sockets together with services to prevent immediate activation.
 # Arm cleanup BEFORE systemctl: even a failed transaction may stop units.
 if [ "$1" = pipewire ]; then
  paused_stack=1
  stack="pipewire-pulse.socket pipewire-pulse.service pipewire.socket pipewire.service"
 else
  stack="pulseaudio.socket pulseaudio.service"
 fi
 set --
 for unit in $stack; do
  if was_active "$unit"; then set -- "$@" "$unit"; restore_units="$unit $restore_units"; fi
 done
 log "Temporarily pausing desktop audio/video: $*"
 user_systemctl stop "$@"
}
# Check the restored desktop, not just systemd's active state. Run all
# PipeWire and D-Bus probes as the original user, with one overall deadline.
check_desktop() {
 phase=$1
 was_active pipewire.service && was_active wireplumber.service || return 0
 if ! command -v timeout >/dev/null || ! command -v python3 >/dev/null; then
  log 'Desktop readiness check skipped (needs timeout and python3).'
  return 0
 fi
 set --
 if [ "$phase" = after ]; then
  for device in /sys/class/video4linux/video[0-9]*; do
   [ -e "$device" ] || continue
   node=/dev/${device##*/}
   if capture_node "$node"; then set -- "$@" "$node"; fi
  done
  if [ "$#" -eq 0 ]; then
   log 'WARNING: no HwsCapturePro video node found after reload.'
   return 0
  fi
 fi
 log "Checking desktop $phase insmod (up to 5 s). $*"
 if ! user_command timeout -k 1s 5s python3 -I -u - "$phase" "$@" <<'PY'
import json, shutil, subprocess, sys, time
start = time.monotonic()
before = sys.argv[1] == "before"
nodes = set(sys.argv[2:])
def report(message):
    print("[HwsCapturePro] +%.2fs %s" % (time.monotonic() - start, message))
def query(*args):
    try:
        return subprocess.check_output(args, timeout=1, stderr=subprocess.DEVNULL)
    except (OSError, subprocess.SubprocessError):
        return b""
if not shutil.which("pw-dump"):
    report("PipeWire probe skipped: pw-dump unavailable")
    sys.exit(0)
check_portal = bool(not before and shutil.which("gdbus") and
                    query("systemctl", "--user", "is-active", "xdg-desktop-portal.service").strip() == b"active")
source = False
connected = False
reported_missing = False
while True:
    if not source:
        try:
            graph = json.loads(query("pw-dump"))
        except ValueError:
            graph = None
        if isinstance(graph, list):
            if not connected:
                report("PipeWire connected")
                connected = True
            props_list = [(obj.get("info") or {}).get("props") or {} for obj in graph]
            if before:
                if any(p.get("application.process.binary") == "wireplumber" or
                       str(p.get("application.name", "")).lower().startswith("wireplumber")
                       for p in props_list):
                    report("WirePlumber connected to PipeWire before module insertion")
                    break
                time.sleep(0.2)
                continue
            paths = set()
            for props in props_list:
                if str(props.get("media.class", "")).startswith("Video/Source"):
                    paths.add(props.get("api.v4l2.path") or props.get("object.path"))
            source = not nodes or nodes.issubset(paths)
            if source and nodes:
                report("PipeWire published " + ", ".join(sorted(nodes)))
            elif not source and not reported_missing and time.monotonic() - start > 3:
                reported_missing = True
                report("Waiting for video sources: " + ", ".join(sorted(nodes - paths)))
    if source:
        if not check_portal:
            report("Camera portal check skipped (inactive or gdbus unavailable)")
            break
        reply = query("gdbus", "call", "--session", "--dest", "org.freedesktop.portal.Desktop",
                      "--object-path", "/org/freedesktop/portal/desktop",
                      "--method", "org.freedesktop.DBus.Properties.Get",
                      "org.freedesktop.portal.Camera", "IsCameraPresent")
        if reply and (not nodes or b"true" in reply):
            report("Camera portal responded: " + reply.decode().strip())
            break
    time.sleep(0.3)
PY
 then
  log 'WARNING: desktop readiness not confirmed. Run bash test.sh camera as your desktop user.'
 fi
}
restore_desktop() {
 [ -n "$restore_units" ] || return 0
 restore_failed=0
 for unit in $restore_units; do
  log "Restoring $unit for $session_user ..."
  user_systemctl start "$unit" || log "Start request failed for $unit"
 done
 # Starting PipeWire may activate WirePlumber through a Wants dependency.
 # Respect an already stopped session manager.
 if [ "$paused_stack" -eq 1 ] && ! was_active wireplumber.service &&
    user_systemctl is-active --quiet wireplumber.service; then
  if ! user_systemctl stop wireplumber.service; then
   log 'ERROR: could not return WirePlumber to its previously stopped state.'
   restore_failed=1
  fi
 fi
 for unit in $restore_units; do
  if ! user_systemctl is-active --quiet "$unit"; then
   log "ERROR: $unit not active. As $session_user run: systemctl --user start $unit"
   restore_failed=1
  else
   log "$unit restored and active."
  fi
 done
 # Keep the recovery list armed until all original units are active.
 [ "$restore_failed" -eq 0 ] || return 1
 restore_units=
}
cleanup() {
 result=$?
 trap '' HUP INT TERM
 trap - 0
 if ! restore_desktop; then sleep 1;restore_desktop || result=1;fi
 if [ "$paused_stack" -eq 1 ] && [ "$reload" -eq 0 ] && [ "$result" -eq 0 ]; then check_desktop before;fi
 log "Finished; exit status=$result"
 exit "$result"
}
if [ "$reload" -eq 2 ]; then
 diagnostics
 exit 0
fi
trap cleanup 0
trap 'exit 129' HUP
trap 'exit 130' INT
trap 'exit 143' TERM
log "Script directory: $script_dir"
log "Mode: unload (reload=$reload)"
diagnostics
if [ ! -d "/sys/module/$MODULE" ]; then
 log 'Already unloaded; skipping service stop.'
elif rmmod "$MODULE"; then
 log 'Driver unloaded without interrupting desktop services.'
else
 if [ -n "$session_user" ] && [ "$session_user" != root ] &&
    [ -n "$session_uid" ] && command -v runuser >/dev/null 2>&1 &&
    [ -S "/run/user/$session_uid/bus" ] && snapshot_session; then
  if was_active wireplumber.service && { server_busy pipewire.service || server_busy wireplumber.service; }; then
   restore_units=wireplumber.service
   log 'Stopping WirePlumber temporarily ...'
   if ! user_systemctl stop wireplumber.service; then
    log 'ERROR: cannot stop WirePlumber.'; diagnostics; exit 1
   fi
   wait_for_release
  fi
 else
  active_units=
  log 'No usable desktop snapshot; skipping service control.'
 fi
 log "Retrying $MODULE unload ..."
 if ! rmmod "$MODULE"; then
  server=
  if server_busy pipewire.service; then server=pipewire
  elif server_busy pulseaudio.service; then server=pulseaudio;fi
  if [ -n "$server" ]; then
   if ! pause_server "$server"; then
    log 'ERROR: cannot pause audio server.'; diagnostics; exit 1
   fi
   wait_for_release
   log "Retrying $MODULE unload after releasing server handles ..."
   if ! rmmod "$MODULE"; then
    log 'ERROR: still busy or unload failed. No forced unload attempted.'
    diagnostics; exit 1
   fi
  else
   log 'ERROR: unload failed. No forced unload attempted.'
   diagnostics
   log 'Close affected capture clients, including deleted device handles and mappings. Other cards may also be listed.'
   exit 1
  fi
 fi
 log 'Driver unloaded successfully.'
fi
if [ "$reload" -eq 1 ]; then
 # Match the working two-command flow: finish desktop recovery before
 # the driver registers new devices. EXIT retries any incomplete recovery.
 if restore_desktop; then
  check_desktop before
 else
  log 'Desktop recovery incomplete; will retry on exit.'
 fi
 log "Loading $script_dir/$MODULE.ko ..."
 sh "$script_dir/load.sh" || exit 1
 if insmod "$script_dir/$MODULE.ko" "fixed_fps=$fps"; then
  log 'Driver loaded successfully.'
  check_desktop after
  if [ -r "/sys/module/$MODULE/version" ]; then
   printf '[%s] Loaded version=' "$MODULE"; cat "/sys/module/$MODULE/version"
  fi
 else
  log 'ERROR: module load failed. Inspect: sudo dmesg | tail -n 80'
  exit 1
 fi
fi
exit 0

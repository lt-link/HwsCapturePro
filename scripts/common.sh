#!/bin/bash
# Shared installer paths; source this from scripts/ only.
set -euo pipefail
TOP=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)
MODULE=HwsCapturePro
VERSION=$(sed -n 's/^PACKAGE_VERSION="\([0-9.]*\)"$/\1/p' "$TOP/src/dkms.conf")
[[ $VERSION =~ ^[0-9]+(\.[0-9]+)+$ ]] || { echo '[HWS] Invalid package version'; exit 1; }
KVER=$(uname -r)
STATE=/usr/local/share/HwsCapturePro
log() { printf '[HWS] %s\n' "$*"; }
die() { log "ERROR: $*" >&2; exit 1; }
root_required() { [[ $(id -u) == 0 ]] || die 'Run with sudo bash, or as root.'; }
need() { command -v "$1" >/dev/null 2>&1 || die "Missing tool: $1"; }
valid_kernel() { [[ $KVER =~ ^[a-zA-Z0-9._+-]+$ ]] || die 'Invalid kernel release'; }
# Run only after the replacement has built successfully. A child process
# keeps its session cleanup independent of the parent build/log traps.
migrate_previous_driver() {
 local old
 for old in hwscapture hwscapturepro; do
  bash "$TOP/scripts/migrate-legacy.sh" "$KVER" "$LOAD" "$old" || return 1
 done
}
start_log() {
 local label=$1
 LOGDIR=${HWS_LOG_DIR:-$TOP/logs}
 if ! mkdir -p -- "$LOGDIR" 2>/dev/null || [[ ! -w $LOGDIR ]]; then LOGDIR=$(mktemp -d /tmp/HwsCapturePro-logs.XXXXXX); fi
 LOGFILE=$LOGDIR/$label-$(date +%Y%m%d-%H%M%S)-$$.log
 exec > >(tee -a "$LOGFILE") 2>&1
 log "Log: $LOGFILE"
 trap 'rc=$?; if (( rc )); then printf "[HWS] Failed (%s). See %s\n" "$rc" "$LOGFILE"; fi' EXIT
}
# Same source set for DKMS, manual and Kylin installations.
DRIVER_FILES=("$TOP"/src/{hws_sg.c,hws_audio.h,hws_compat.h,hws_config.h,hws_diagnostics.h,hws_formats.h,hws_modes.h,hws_pixels.h,hws_products.h,hws_startup.h,hws_state.h,hws_text_masks.h,hws_video.h,Makefile,dkms.conf})
FPS_CONF=/etc/modprobe.d/HwsCapturePro-fps.conf
FPS_MODE=--vfr
fps_owned() {
 [[ -f $FPS_CONF && ! -L $FPS_CONF ]] &&
  [[ $(cat "$FPS_CONF") =~ ^"# Managed by HwsCapturePro installer"$'\n'"options HwsCapturePro fixed_fps="[01]$ ]]
}
check_fps_config() {
 if [[ -e $FPS_CONF || -L $FPS_CONF ]]; then
  fps_owned || die "Preserving custom configuration: $FPS_CONF"
 fi
 case $FPS_MODE in
  --vfr) FIXED_FPS=0; FPS_EXPECTED=N;;
  --cfr) FIXED_FPS=1; FPS_EXPECTED=Y;;
  *) die 'Invalid frame rate mode';;
 esac
 log "Frame rate mode=$FPS_MODE fixed_fps=$FIXED_FPS (all cards)"
}
save_fps_config() {
 local tmp
 mkdir -p -- "$(dirname "$FPS_CONF")"
 tmp=$(mktemp "$FPS_CONF.XXXXXX")
 if ! printf '# Managed by HwsCapturePro installer\noptions HwsCapturePro fixed_fps=%s\n' "$FIXED_FPS" > "$tmp" ||
    ! chmod 0644 "$tmp" || ! mv -fT -- "$tmp" "$FPS_CONF"; then
  rm -f -- "$tmp"
  die "Cannot save $FPS_CONF"
 fi
}
verify_fps() {
 [[ $(cat /sys/module/HwsCapturePro/parameters/fixed_fps) == "$FPS_EXPECTED" ]] ||
  die "Loaded frame rate mode mismatch. Check /etc/modprobe.d and reload."
 log "Verified fixed_fps=$FPS_EXPECTED"
}
copy_source() {
 local dest=$1 file
 mkdir -p -- "$dest"
 for file in "${DRIVER_FILES[@]}"; do
  install -m 0644 -- "$file" "$dest/" || return 1
 done
}
save_tools() {
 [[ $TOP == "$STATE" ]] && return 0
 mkdir -p "$STATE"/{scripts,src,doc,play,tests} || return 1
 local dir file
 for dir in scripts doc play tests; do
  for file in "$TOP/$dir"/*; do
   case $dir/${file##*/} in
    doc/UserGuideforLinux.*.html|scripts/*.sh|scripts/89-HwsCapturePro-media.rules|play/*.sh|tests/test-*.sh)
     [[ ! -f $file ]] || install -m 0644 "$file" "$STATE/$dir/" || return 1;;
   esac
  done
 done
 copy_source "$STATE/src" || return 1
 for file in "$TOP"/src/{rmmod,load}.sh "$TOP/setup.sh" "$TOP/test.sh"; do
  [[ -f $file ]] && install -m 0644 "$file" "$( [[ $file == */src/* ]] && echo "$STATE/src/" || echo "$STATE/" )" || return 1
 done
 printf '%s\n' "$VERSION" > "$STATE/installed-version"
}
unload_current() {
 if [[ -d /sys/module/HwsCapturePro ]]; then
  log 'Stopping capture handles and unloading current module (no forced unload).'
  bash "$TOP/src/rmmod.sh" || die 'Module still busy; close applications and inspect printed handles.'
 fi
 require_unloaded
 log 'Confirmed: running driver has completely unloaded.'
}
require_unloaded() {
 [[ ! -d /sys/module/HwsCapturePro ]] || die 'Driver is still loaded/reloaded. No further package files will be removed; close device users and retry.'
}
configure_autoload() {
 local file=/etc/modules-load.d/HwsCapturePro.conf
 if [[ -e $file ]] && ! grep -q '^# Managed by HwsCapturePro installer$' "$file"; then
  die "$file exists but is not managed by this installer; preserve it and configure manually."
 fi
 mkdir -p /etc/modules-load.d
 printf '# Managed by HwsCapturePro installer\nHwsCapturePro\n' > "$file"
}

install_build_dependencies() {
 local mode=$1
 local extra=()
 [[ $mode != dkms ]] || extra=(dkms)
 if command -v apt-get >/dev/null; then
  apt-get update
  apt-get install -y build-essential "linux-headers-$KVER" kmod "${extra[@]}"
 elif command -v dnf >/dev/null; then
  dnf install -y gcc make "kernel-devel-$KVER" elfutils-libelf-devel kmod "${extra[@]}"
 elif command -v yum >/dev/null; then
  yum install -y gcc make "kernel-devel-$KVER" elfutils-libelf-devel kmod "${extra[@]}"
 else die 'Install matching kernel development packages, gcc, make and kmod manually.';fi
}

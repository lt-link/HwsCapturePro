#!/bin/bash
# Internal installer step. All generations bind the same PCI devices.
source "$(dirname -- "$0")/common.sh"
root_required
shopt -u nocasematch nocaseglob
[[ $# == 3 && $2 =~ ^[01]$ ]] || die 'Expected target kernel, load flag and legacy module name'
# Do not accept arbitrary module names or the case-sensitive new driver.
case $3 in
 hwscapture) unload_option=--legacy-capture ;;
 hwscapturepro) unload_option=--legacy-pro ;;
 *) die 'Unknown legacy module' ;;
esac
legacy=$3
KVER=$1
valid_kernel
case ${LC_ALL:-${LC_MESSAGES:-${LANG:-en}}} in zh*) zh=1;; *) zh=0;; esac
message() { if (( zh )); then log "$1"; else log "$2";fi; }
busy() {
 message "旧驱动 $legacy 仍在使用或无法卸载。请关闭 OBS、相机及音频采集程序后重试。" \
         "Cannot unload $legacy. Close OBS, camera and audio capture programs and retry."
 exit 1
}
legacy_absent() { [[ ! -d /sys/module/${legacy} ]] || busy; }
conf=/etc/modules-load.d/${legacy}.conf
unit=/etc/systemd/system/${legacy}-kylin.service
old_unit=/etc/systemd/system/hwsuhdx1.service
loader=/opt/${legacy}/kylin-load.sh
base=/lib/modules/$KVER
versions=()
units=()
files=()
needs_index=0
# DKMS 2 and 3 use "name, version" and "name/version" respectively.
read_versions() {
 local status line v
 versions=()
 if ! command -v dkms >/dev/null; then
  [[ ! -d /var/lib/dkms/${legacy} || -z $(ls -A /var/lib/dkms/${legacy}) ]] || die "Missing dkms. Install DKMS to remove the old ${legacy} registration."
  return 0
 fi
 status=$(LC_ALL=C dkms status) || die 'Cannot check DKMS registrations.'
 while IFS= read -r line; do
  [[ $line =~ ^"$legacy"[/,[:space:]][[:space:]]*([^,:[:space:]]+) ]] || continue
  v=${BASH_REMATCH[1]}
  [[ $v =~ ^[a-zA-Z0-9][a-zA-Z0-9._+~-]*$ ]] || die "Invalid ${legacy} DKMS version: $v"
  if (( ! ${#versions[@]} )) || [[ " ${versions[*]} " != *" $v "* ]]; then versions+=("$v");fi
 done <<< "$status"
}
# Only the exact old module name. Never remove a module tree, generic
# helper directory, custom service, or a symlink's target.
collect_files() {
 local path indexed
 files=()
 indexed=$(modinfo -k "$KVER" -n "$legacy" 2>/dev/null) || indexed=
 if [[ -n $indexed ]]; then
  needs_index=1
  case $indexed in
   "$base"/*|"/usr/lib/modules/$KVER/"*) ;;
   *) die "Unexpected ${legacy} module path: $indexed";;
  esac
 fi
 for path in "$base"/{extra,updates,updates/dkms,misc,weak-updates}/${legacy}.ko{,.xz,.gz,.zst} \
             "/opt/${legacy}/ko/$KVER/${legacy}.ko" "/opt/HWS/ko/$KVER/${legacy}.ko" "$indexed"; do
  [[ -f $path || -L $path ]] || continue
  case ${path##*/} in
   ${legacy}.ko|${legacy}.ko.xz|${legacy}.ko.gz|${legacy}.ko.zst) ;;
   *) die "Unexpected ${legacy} file: $path";;
  esac
  if [[ -f $path ]]; then
   [[ $(modinfo -F name "$path") == ${legacy} ]] || die "Cannot verify module identity, preserving $path"
  fi
  if [[ $path == "$base"/* || $path == "/usr/lib/modules/$KVER/"* ]]; then needs_index=1;fi
  files+=("$path")
 done
}
read_versions
collect_files
if [[ -e $unit || -L $unit ]]; then
 [[ -f $unit && ! -L $unit ]] && grep -Fqx "# Managed by $legacy kylin installer" "$unit" ||
  die "Custom service detected, preserving $unit"
 units+=("$unit")
fi
# An older Kylin package used a shared service name. Require its HWS signature.
if [[ $legacy == hwscapture && -f $old_unit && ! -L $old_unit ]] && grep -qx 'Description=Load hwscapture kernel module' "$old_unit" &&
   grep -q '^ExecStart=.*/hwscapture\.ko ' "$old_unit"; then units+=("$old_unit");fi
if [[ -e $conf || -L $conf ]]; then
 [[ -f $conf && ! -L $conf ]] || die "Preserving unexpected path: $conf"
 entries=$(sed -E 's/#.*$//;s/^[[:space:]]+//;s/[[:space:]]+$//;/^$/d' "$conf")
 [[ $entries == ${legacy} || -z $entries ]] ||
  die "Preserving custom configuration. Check $conf"
fi
owned_loader=0
if [[ -f $loader && ! -L $loader ]] && grep -Fqx "# Managed by $legacy kylin installer" "$loader"; then owned_loader=1;fi
if [[ ! -d /sys/module/${legacy} && ! -f $conf && $needs_index == 0 && $owned_loader == 0 ]] &&
   (( ${#files[@]} + ${#units[@]} + ${#versions[@]} == 0 )); then exit 0;fi
# Offline builds must not silently uninstall the active system's driver.
if [[ $KVER != "$(uname -r)" || $2 == 0 ]]; then
 die "Legacy ${legacy} detected. Run setup.sh on the running kernel to migrate before an offline installation."
fi
message "检测到旧驱动 ${legacy}，正在自动卸载。" "Removing the previous ${legacy} driver automatically."
if (( ${#units[@]} )); then need systemctl;fi
if (( ${#versions[@]} )); then needs_index=1;fi
if (( needs_index )); then need depmod;fi
if [[ -d /sys/module/${legacy} ]]; then
 bash "$TOP/src/rmmod.sh" "$unload_option" || busy
fi
legacy_absent
for path in ${units[@]+"${units[@]}"}; do
 systemctl stop "${path##*/}"
 legacy_absent
 systemctl disable "${path##*/}"
 rm -- "$path"
 systemctl daemon-reload
done
for v in ${versions[@]+"${versions[@]}"}; do
 legacy_absent
 log "DKMS remove ${legacy}/$v"
 dkms remove -m "$legacy" -v "$v" --all
done
# DKMS may have restored a previously installed manual copy.
if (( ${#versions[@]} )); then
 read_versions
 (( ${#versions[@]} == 0 )) || die "Old ${legacy} DKMS registrations remain."
 collect_files
fi
for path in ${files[@]+"${files[@]}"}; do
 [[ -f $path || -L $path ]] || continue
 legacy_absent
 log "Removing $path"
 rm -- "$path"
done
legacy_absent
if [[ -f $conf ]]; then rm -- "$conf";fi
if (( owned_loader )); then rm -- "$loader";fi
if (( needs_index )); then depmod -a "$KVER";fi
legacy_absent
if modinfo -k "$KVER" "$legacy" >/dev/null 2>&1; then
 die "An old ${legacy} module remains: $(modinfo -k "$KVER" -n "$legacy")"
fi
# Previous Pro profiles are global. Preserve them for other kernel copies.
if [[ $legacy == hwscapturepro ]]; then
 keep=0
 for candidate in /lib/modules/*/{extra,updates,updates/dkms,weak-updates,misc}/hwscapturepro.ko{,.xz,.gz,.zst} /opt/hwscapturepro/ko/*/hwscapturepro.ko; do
  if [[ -f $candidate || -L $candidate ]]; then keep=1;break;fi
 done
 if (( ! keep )); then
  fps=/etc/modprobe.d/hwscapturepro-fps.conf
  if [[ -f $fps && ! -L $fps && $(cat "$fps") =~ ^"# Managed by hwscapturepro installer"$'\n'"options hwscapturepro fixed_fps="[01]$ ]]; then
   rm -- "$fps"
  fi
  old_rule=/etc/udev/rules.d/89-hwscapturepro-media.rules
  if [[ -f $old_rule && ! -L $old_rule ]] &&
     sed 's/HwsCapturePro/hwscapturepro/g' "$TOP/scripts/89-HwsCapturePro-media.rules" | cmp -s - "$old_rule"; then
   rm -- "$old_rule"
  fi
  bash "$TOP/scripts/hws-alsa.sh" --remove-legacy
 fi
fi
message "旧驱动 $legacy 已卸载。" "Removed $legacy."

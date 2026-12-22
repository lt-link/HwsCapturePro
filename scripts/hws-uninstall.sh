#!/bin/bash
source "$(dirname -- "${BASH_SOURCE[0]}")/common.sh"
while (( $# )); do
 case $1 in
 --kernel) shift; (( $# )) || die '--kernel needs value';KVER=$1;;
 -h|--help) echo 'sudo bash scripts/hws-uninstall.sh [--kernel RELEASE] (removes this package version; never reboots)';exit 0;;
 *) die "Unknown option: $1";; esac;shift
done
root_required;valid_kernel;start_log uninstall
need depmod
KYL_UNIT=/etc/systemd/system/HwsCapturePro-kylin.service
KYL_KO=/opt/HwsCapturePro/ko/$KVER/HwsCapturePro.ko
KYL_LOADER=/opt/HwsCapturePro/kylin-load.sh
# Stop only our loader before unloading; do not delete anything while busy.
if [[ -f $KYL_UNIT ]] && grep -q '^# Managed by HwsCapturePro kylin installer$' "$KYL_UNIT"; then
 need systemctl
 systemctl stop HwsCapturePro-kylin.service
fi
log 'Step 1: unload running driver; retain all package files on failure.'
unload_current
require_unloaded
log 'Step 2: driver absent; removing installed package.' 
if command -v dkms >/dev/null && [[ -n $(dkms status -m "$MODULE" -v "$VERSION") ]]; then
 require_unloaded
 dkms remove -m "$MODULE" -v "$VERSION" --all
fi
# Only the exact manual module path belonging to this package version.
MANUAL=/lib/modules/$KVER/extra/HwsCapturePro.ko
if [[ -f $MANUAL ]]; then
 need modinfo
 if [[ $(modinfo -F version "$MANUAL") == "$VERSION" ]]; then require_unloaded;rm -- "$MANUAL";
 else log "Preserving a different version at $MANUAL";fi
fi
# Remove the exact Kylin fallback for this version/kernel after successful unload.
if [[ -f $KYL_KO ]]; then
 need modinfo
 if [[ ! -L $KYL_KO && $(modinfo -F version "$KYL_KO") == "$VERSION" ]]; then
  require_unloaded
  rm -- "$KYL_KO"
  if [[ -f /opt/HwsCapturePro/ko/$KVER/.HwsCapturePro-version ]] && [[ $(cat "/opt/HwsCapturePro/ko/$KVER/.HwsCapturePro-version") == "$VERSION" ]]; then
   rm -- "/opt/HwsCapturePro/ko/$KVER/.HwsCapturePro-version"
  fi
  rmdir -- "/opt/HwsCapturePro/ko/$KVER" 2>/dev/null || true
 else log "Preserving a different or linked Kylin module: $KYL_KO";fi
fi
remaining_kylin=0
for candidate in /opt/HwsCapturePro/ko/*/HwsCapturePro.ko; do
 if [[ -f $candidate ]]; then remaining_kylin=1;break;fi
done
if (( remaining_kylin == 0 )); then
 if [[ -f $KYL_UNIT ]] && grep -q '^# Managed by HwsCapturePro kylin installer$' "$KYL_UNIT"; then
  require_unloaded
  systemctl disable HwsCapturePro-kylin.service
  rm -- "$KYL_UNIT"
  systemctl daemon-reload
 fi
 if [[ -f $KYL_LOADER && ! -L $KYL_LOADER ]] && grep -q '^# Managed by HwsCapturePro kylin installer$' "$KYL_LOADER"; then
  require_unloaded
  rm -- "$KYL_LOADER"
 fi
fi
DEST=/usr/src/$MODULE-$VERSION
if [[ -f $DEST/.HwsCapturePro-owned && ! -L $DEST ]]; then
 require_unloaded
 case $DEST in /usr/src/HwsCapturePro-[0-9]*) rm -rf -- "$DEST";; esac
fi
if [[ -f /etc/modules-load.d/HwsCapturePro.conf ]] && grep -q '^# Managed by HwsCapturePro installer$' /etc/modules-load.d/HwsCapturePro.conf; then
 # Leave autoload enabled if another version remains installed for this kernel.
 depmod -a "$KVER"
 if ! modinfo -k "$KVER" "$MODULE" >/dev/null 2>&1; then rm -- /etc/modules-load.d/HwsCapturePro.conf;fi
fi
depmod -a "$KVER"
# Keep shared settings for other installed kernels, including Kylin.
if (( remaining_kylin == 0 )); then
 keep_settings=0
 for candidate in /lib/modules/*/{extra,updates,updates/dkms,weak-updates}/HwsCapturePro.ko*; do
  if [[ -f $candidate ]]; then keep_settings=1;break;fi
 done
 if (( keep_settings == 0 )); then
  require_unloaded
  if fps_owned; then rm -- "$FPS_CONF";fi
  bash "$TOP/scripts/hws-alsa.sh" --remove
  bash "$TOP/scripts/hws-desktop.sh" remove
 fi
fi
log "Removed package version=$VERSION. Retained helper files under $STATE and all logs. No reboot performed."

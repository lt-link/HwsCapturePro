#!/bin/bash
# Internal Kylin mode: direct module loading, no DKMS registration required.
source "$(dirname -- "${BASH_SOURCE[0]}")/common.sh"
DEPS=0;LOAD=1;AUTOLOAD=1
while (( $# )); do
 case $1 in
  --vfr|--cfr) FPS_MODE=$1;;
  --install-deps) DEPS=1;; --no-load) LOAD=0;; --no-autoload) AUTOLOAD=0;;
  --kernel) shift; (( $# )) || die '--kernel needs a value';KVER=$1;;
  *) die "Unknown Kylin option: $1";;
 esac;shift
done
root_required;valid_kernel;start_log kylin-install
log "Kylin mode: package=$VERSION kernel=$KVER"
check_fps_config
if (( DEPS )); then install_build_dependencies kylin;fi
for tool in make gcc modinfo modprobe insmod install cmp systemctl; do need "$tool";done
[[ -f /lib/modules/$KVER/build/Makefile ]] || die 'Matching kernel development packages are missing.'
[[ -d /run/systemd/system ]] || die 'Kylin compatibility mode requires a running systemd system.'
if command -v dkms >/dev/null && [[ -n $(dkms status -m "$MODULE") ]]; then
 die 'DKMS already manages HwsCapturePro. Use setup.sh to uninstall before switching to Kylin mode.'
fi
if [[ -f /lib/modules/$KVER/extra/HwsCapturePro.ko && ! -f /opt/HwsCapturePro/ko/$KVER/HwsCapturePro.ko ]]; then
 die 'A standard module copy exists. Uninstall it using setup.sh before switching to Kylin mode.'
fi
UNIT=/etc/systemd/system/HwsCapturePro-kylin.service
OPT=/opt/HwsCapturePro/ko/$KVER
LOADER=/opt/HwsCapturePro/kylin-load.sh
for file in "$UNIT" "$LOADER"; do
 if [[ -e $file ]]; then
  [[ ! -L $file ]] && grep -q '^# Managed by HwsCapturePro kylin installer$' "$file" || die "Unmanaged path; preserving $file"
 fi
done
WORK=$(mktemp -d /tmp/HwsCapturePro-build.XXXXXX)
cleanup_build() {
 rc=$?;trap - EXIT
 case $WORK in /tmp/HwsCapturePro-build.??????) [[ -d $WORK && ! -L $WORK ]] && rm -rf -- "$WORK";; esac
 log "Kylin installer finished: status=$rc log=$LOGFILE";exit "$rc"
}
trap cleanup_build EXIT
copy_source "$WORK"
make -C "$WORK" KDIR="/lib/modules/$KVER/build" -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)"
[[ $(modinfo -F version "$WORK/HwsCapturePro.ko") == "$VERSION" ]] || die 'Built module version mismatch'
migrate_previous_driver
# Stop the loader before unloading/replacing the running driver.
if (( LOAD )) && [[ $KVER == "$(uname -r)" ]]; then
 if [[ -f $UNIT ]]; then systemctl stop HwsCapturePro-kylin.service;fi
 unload_current
fi
mkdir -p "$OPT"
[[ ! -L $OPT/HwsCapturePro.ko ]] || die 'Unexpected module symlink in fallback directory'
install -m 0644 "$WORK/HwsCapturePro.ko" "$OPT/HwsCapturePro.ko"
printf '%s\n' "$VERSION" > "$OPT/.HwsCapturePro-version"
save_fps_config
if ! bash "$TOP/scripts/hws-desktop.sh" install; then
 log 'WARNING: desktop naming rules unavailable. Run bash test.sh camera as the desktop user.'
fi
if ! bash "$TOP/scripts/hws-alsa.sh" --install; then
 log 'WARNING: ALSA front profile unavailable. Check scripts/hws-alsa.sh --check after loading. OBS can also use PulseAudio.'
fi
# A standard module copy is useful when allowed, but Kylin may deny its update.
DEST=/lib/modules/$KVER/extra/HwsCapturePro.ko
if mkdir -p "$(dirname "$DEST")" && [[ ! -L $DEST ]] && install -m 0644 "$WORK/HwsCapturePro.ko" "$DEST"; then
 log "Standard copy installed: $DEST"
else log 'WARNING: standard module path blocked; using the /opt copy for direct loading.';fi
if command -v depmod >/dev/null && depmod -a "$KVER"; then :
else log 'WARNING: depmod unavailable/failed; Kylin mode will use direct loading.';fi
install -m 0644 "$TOP/scripts/kylin-load.sh" "$LOADER"
if (( AUTOLOAD )); then
 cat > "$UNIT" <<'UNIT_EOF'
# Managed by HwsCapturePro kylin installer
[Unit]
Description=Load HwsCapturePro driver (Kylin compatibility mode)
After=systemd-modules-load.service
[Service]
Type=oneshot
ExecStart=/bin/bash /opt/HwsCapturePro/kylin-load.sh
RemainAfterExit=yes
[Install]
WantedBy=multi-user.target
UNIT_EOF
 # Replace only the autoload entry created by our standard installer.
 if [[ -f /etc/modules-load.d/HwsCapturePro.conf ]]; then
  if grep -q '^# Managed by HwsCapturePro installer$' /etc/modules-load.d/HwsCapturePro.conf; then
   rm -- /etc/modules-load.d/HwsCapturePro.conf
  else log 'WARNING: custom autoload configuration exists; ask support to check its interaction with Kylin mode.';fi
 fi
 systemctl daemon-reload
 systemctl enable HwsCapturePro-kylin.service
fi
# This convenience copy must not conceal a successfully installed module if
# Kylin policy prohibits writing /usr/local/share. Keep the original package.
if (save_tools); then :
else log 'WARNING: helper copy blocked; retain this original package for uninstall/repair.';fi
if (( LOAD )) && [[ $KVER == "$(uname -r)" ]]; then
 if ! bash "$LOADER"; then die 'Direct driver load failed. Inspect dmesg/signature policy; installation is not reported as successful.';fi
 [[ $(cat /sys/module/HwsCapturePro/version) == "$VERSION" ]] || die 'Loaded module version mismatch'
 verify_fps
 log "Loaded version=$VERSION"
else log 'Installed on disk; not loaded into the running kernel.';fi
log 'Kylin installation completed. Use sudo bash setup.sh for management.'

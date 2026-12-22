#!/bin/bash
source "$(dirname -- "${BASH_SOURCE[0]}")/common.sh"
MODE=auto;LOAD=1;AUTOLOAD=1;DEPS=0;SIGN_KEY=;SIGN_CERT=
while (( $# )); do
 case $1 in
 --vfr|--cfr) FPS_MODE=$1;;
 --dkms) MODE=dkms;; --manual) MODE=manual;; --kylin) MODE=kylin;;
 --kernel) shift; (( $# )) || die '--kernel needs a value'; KVER=$1;;
 --sign-key) shift; (( $# )) || die "--sign-key needs a path";SIGN_KEY=$1;;
 --sign-cert) shift; (( $# )) || die "--sign-cert needs a path";SIGN_CERT=$1;;
 --no-load) LOAD=0;; --no-autoload) AUTOLOAD=0;; --install-deps) DEPS=1;;
 -h|--help) echo 'sudo bash scripts/hws-install.sh [--dkms|--manual|--kylin] [--vfr|--cfr] [--kernel RELEASE] [--no-load] [--no-autoload] [--install-deps] [--sign-key PEM --sign-cert DER]'; exit 0;;
 *) die "Unknown option: $1";; esac; shift
done
root_required;valid_kernel;start_log install
log "Package=$VERSION target=$KVER running=$(uname -r) mode=$MODE"
if [[ $MODE == kylin ]]; then
 args=("$FPS_MODE")
 (( DEPS == 0 )) || args+=(--install-deps)
 (( LOAD != 0 )) || args+=(--no-load)
 (( AUTOLOAD != 0 )) || args+=(--no-autoload)
 [[ -z $SIGN_KEY && -z $SIGN_CERT ]] || die 'Kylin mode uses a pretrusted system signing workflow; contact support for signing.'
 exec bash "$TOP/scripts/hws-install-kylin.sh" --kernel "$KVER" "${args[@]}"
fi
if [[ $MODE == auto ]]; then if command -v dkms >/dev/null; then MODE=dkms;else MODE=manual;fi;fi
check_fps_config
if (( DEPS )); then install_build_dependencies "$MODE";fi
# A managed Kylin installation must be removed before changing modes.
[[ ! -f /opt/HwsCapturePro/ko/$KVER/HwsCapturePro.ko && ! -f /etc/systemd/system/HwsCapturePro-kylin.service ]] || die 'Kylin mode is installed for this kernel. Uninstall it from setup.sh before changing installation mode.'
for tool in make gcc modinfo depmod modprobe install cmp; do need "$tool";done
[[ -f /lib/modules/$KVER/build/Makefile ]] || die "Missing matching kernel headers: /lib/modules/$KVER/build"

log "Selected install mode=$MODE"
# DKMS can use /extra too. Accept our installed version during repair
# only if DKMS and the target kernel both identify the same module.
extra=/lib/modules/$KVER/extra/HwsCapturePro.ko
if [[ $MODE == dkms && -f $extra ]]; then
 need dkms
 # An upgrade may replace an earlier DKMS version in this same path.
 installed_version=$(modinfo -F version "$extra")
 [[ $installed_version =~ ^[0-9]+(\.[0-9]+)+$ && $(modinfo -F name "$extra") == "$MODULE" ]] ||
  die 'Cannot identify the existing /extra module. Check modinfo before switching installation modes.'
 dkms_target=$(LC_ALL=C dkms status -m "$MODULE" -v "$installed_version" -k "$KVER")
 if [[ $dkms_target != *": installed"* ||
       ! $extra -ef $(modinfo -k "$KVER" -n "$MODULE") ]]; then
  die 'A standard module copy exists. Uninstall it using setup.sh before switching to DKMS.'
 fi
fi
if [[ -n $SIGN_KEY || -n $SIGN_CERT ]]; then
 [[ $MODE == manual && -f $SIGN_KEY && -f $SIGN_CERT ]] || die "Signing options require --manual and both existing key/certificate files. DKMS uses distro signing configuration."
 [[ -x /lib/modules/$KVER/build/scripts/sign-file ]] || die "Kernel sign-file tool missing"
fi
# Never disable Secure Boot or silently import keys.
if command -v mokutil >/dev/null; then mokutil --sb-state || true;fi
if [[ $MODE == dkms ]]; then
 need dkms
 DEST=/usr/src/$MODULE-$VERSION
 if [[ -e $DEST ]]; then
  [[ -d $DEST && ! -L $DEST ]] || die "Unexpected source path: $DEST"
  for file in "${DRIVER_FILES[@]}"; do
   cmp -s "$file" "$DEST/$(basename "$file")" || die "Same version contains different source/config: $DEST. Uninstall this version first, or issue a new version."
  done
 else copy_source "$DEST";printf 'HwsCapturePro installer\n' > "$DEST/.HwsCapturePro-owned";fi
 status=$(dkms status -m "$MODULE" -v "$VERSION")
 if [[ -z $status ]]; then dkms add -m "$MODULE" -v "$VERSION";fi
 dkms build -m "$MODULE" -v "$VERSION" -k "$KVER"
 migrate_previous_driver
 if (( LOAD )) && [[ $KVER == "$(uname -r)" ]]; then unload_current;fi
 dkms install -m "$MODULE" -v "$VERSION" -k "$KVER"
else
 if command -v dkms >/dev/null && [[ -n $(dkms status -m "$MODULE") ]]; then
  die 'DKMS already manages HwsCapturePro. Use --dkms, or uninstall the DKMS package before manual install.'
 fi
 WORK=$(mktemp -d /tmp/HwsCapturePro-build.XXXXXX)
 cleanup_build() {
  rc=$?;trap - EXIT
  case $WORK in /tmp/HwsCapturePro-build.??????) [[ -d $WORK && ! -L $WORK ]] && rm -rf -- "$WORK";; esac
  log "Installer finished: status=$rc log=$LOGFILE";exit "$rc"
 }
 trap cleanup_build EXIT
 copy_source "$WORK"
 make -C "$WORK" KDIR="/lib/modules/$KVER/build" -j"$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 2)"
 if [[ -n $SIGN_KEY ]]; then
  /lib/modules/"$KVER"/build/scripts/sign-file sha256 "$SIGN_KEY" "$SIGN_CERT" "$WORK/HwsCapturePro.ko"
  log "Built module signed; certificate must already be trusted by the target kernel."
 fi
 [[ $(modinfo -F version "$WORK/HwsCapturePro.ko") == "$VERSION" ]] || die 'Built module version mismatch'
 migrate_previous_driver
 if (( LOAD )) && [[ $KVER == "$(uname -r)" ]]; then unload_current;fi
 DEST=/lib/modules/$KVER/extra/HwsCapturePro.ko
 mkdir -p "$(dirname "$DEST")"
 if [[ -f $DEST ]]; then cp -p "$DEST" "$LOGDIR/HwsCapturePro-$KVER-before-$$.ko";fi
 install -m 0644 "$WORK/HwsCapturePro.ko" "$DEST"
fi
save_fps_config
if ! bash "$TOP/scripts/hws-desktop.sh" install; then
 log 'WARNING: desktop naming rules unavailable. Run bash test.sh camera as the desktop user.'
fi
if ! bash "$TOP/scripts/hws-alsa.sh" --install; then
 log 'WARNING: ALSA front profile unavailable. Check scripts/hws-alsa.sh --check after loading. OBS can also use PulseAudio.'
fi
depmod -a "$KVER"
save_tools
if (( AUTOLOAD )); then configure_autoload;fi
log "Installed module: $(modinfo -k "$KVER" -n "$MODULE")"
if (( LOAD )) && [[ $KVER == "$(uname -r)" ]]; then
 if ! modprobe "$MODULE"; then
  die 'Module installed but load failed. Inspect dmesg. If a key was rejected, enroll a trusted signing certificate using your distribution DKMS/MOK procedure; see the HTML installation guide in doc/.'
 fi
 [[ $(cat /sys/module/HwsCapturePro/version) == "$VERSION" ]] || die 'Loaded module version mismatch'
 verify_fps
 log "Loaded version=$(cat /sys/module/HwsCapturePro/version)"
else log 'Installed on disk; not loaded into the running kernel.';fi
log 'Installation completed. Management menu: sudo bash setup.sh'

#!/bin/bash
# Install or verify the ALSA front PCM for HwsCapturePro. No module reload.
set -euo pipefail
profile=/usr/share/alsa/cards/HwsCapturePro.conf
log() { printf '[HWS] %s\n' "$*"; }
fail() { log "ERROR: $*" >&2; exit 1; }

# Loaded in the cards namespace by alsa-lib for card->driver only.
# Each HWS capture endpoint is a separate card, always PCM device 0.
profile_text() {
 cat <<'ALSA_EOF'
# Managed by HwsCapturePro installer
<confdir:pcm/front.conf>
HwsCapturePro.pcm.front.!0 {
    @args [ CARD ]
    @args.CARD { type string }
    type plug
    slave.pcm {
        type hw
        card $CARD
        device 0
    }
}
ALSA_EOF
}

check_inputs() {
 local ids list card pcm missing=0
 [[ -r /proc/asound/cards ]] || fail 'ALSA card list unavailable.'
 ids=$(awk -F'[][]' '$3 ~ /^:[[:space:]]*HwsCapturePro[[:space:]]+-/ {gsub(/[[:space:]]/, "", $2);print $2}' /proc/asound/cards)
 [[ -n $ids ]] || fail 'No HwsCapturePro sound cards registered.'
 command -v arecord >/dev/null || fail 'Install alsa-utils to check PCM names.'
 list=$(timeout -k 2s 10s arecord -L) || fail 'Cannot list ALSA inputs.'
 while IFS= read -r card; do
  pcm="front:CARD=$card,DEV=0"
  if grep -Fxq -- "$pcm" <<< "$list" || grep -Fxq -- "front:CARD=$card" <<< "$list"; then
   log "OK $pcm"
  else
   log "Missing $pcm. Check the ALSA profile. OBS Custom PCM: hw:CARD=$card,DEV=0 (48000 Hz)."
   missing=1
  fi
 done <<< "$ids"
 return "$missing"
}

case ${1:-} in
 --check) check_inputs;exit 0;;
 --remove-legacy)
  [[ $(id -u) == 0 ]] || fail 'Run with sudo bash.'
  old=/usr/share/alsa/cards/HWSCapturePro.conf
  if [[ -f $old && ! -L $old ]] &&
     profile_text | sed -e 's/HwsCapturePro installer/hwscapturepro installer/' -e 's/HwsCapturePro\.pcm/HWSCapturePro.pcm/' | cmp -s - "$old"; then
   rm -- "$old"
   log "Removed previous profile $old"
  fi
  exit 0;;
 --install|--remove) [[ $(id -u) == 0 ]] || fail 'Run with sudo bash.';;
 *) echo 'Usage: bash scripts/hws-alsa.sh --install|--check|--remove';exit 2;;
esac
if [[ -e $profile || -L $profile ]]; then
 if [[ -L $profile || ! -f $profile ]] || ! profile_text | cmp -s - "$profile"; then
  log "Preserving custom file: $profile"
  [[ $1 == --remove ]] && exit 0
  exit 1
 fi
 if [[ $1 == --remove ]]; then
  rm -- "$profile"
  log "Removed $profile"
 else log "ALSA profile already installed: $profile";fi
 exit 0
fi
if [[ $1 == --remove ]]; then exit 0;fi
[[ -r /usr/share/alsa/pcm/front.conf && -d /usr/share/alsa/cards ]] ||
 fail 'Cannot find the standard ALSA profiles under /usr/share/alsa.'
tmp=$(mktemp "$profile.XXXXXX")
trap 'rm -f -- "$tmp"' EXIT
profile_text > "$tmp"
chmod 0644 "$tmp"
# Publish atomically without replacing a pre-existing file.
ln -T -- "$tmp" "$profile"
log "Installed $profile. Restart OBS and select 48000 Hz."

#!/bin/bash
# Install before loading the module. Do not restart the desktop or trigger other devices.
set -euo pipefail
fail() { echo "[HwsCapturePro] $*" >&2; exit 1; }
[[ $EUID == 0 && $# == 1 && ( $1 == install || $1 == remove ) ]] ||
 fail 'Usage: sudo bash scripts/hws-desktop.sh install|remove'
base=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
manage_rule() (
 name=89-HwsCapturePro-media.rules
 src=$base/$name
 dst=/etc/udev/rules.d/$name
 if [[ $1 == remove && ! -e $dst && ! -L $dst ]]; then exit 0; fi
 [[ -f $src && ! -L $src ]] || fail "Missing or linked rules: $src"
 if [[ -L $dst || -e $dst ]]; then
  if [[ -L $dst || ! -f $dst ]] || ! cmp -s -- "$src" "$dst"; then
   echo "[HwsCapturePro] Preserved custom rules: $dst"
   if [[ $1 == remove ]]; then exit 0; fi
   exit 1
  fi
 fi
 if [[ $1 == install ]]; then
  if [[ ! -e $dst ]]; then
   mkdir -p /etc/udev/rules.d
   tmp=$(mktemp "$dst.XXXXXX")
   trap 'rm -f -- "$tmp"' EXIT
   install -m 0644 -- "$src" "$tmp"
   ln -T -- "$tmp" "$dst"
  fi
 else
  rm -- "$dst"
 fi
)
manage_rule "$1"
if ! udevadm control --reload-rules; then
 echo '[HwsCapturePro] Rules changed on disk. Restart the system to refresh desktop device names.' >&2
else
 echo "[HwsCapturePro] Desktop rules: $1. Changes apply on device registration."
fi

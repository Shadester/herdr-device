#!/bin/sh
# Print a Wi-Fi QR code for the device camera. Asks for the password without echoing it.
set -e
command -v qrencode >/dev/null || { echo "brew install qrencode" >&2; exit 1; }
printf 'SSID: '; read -r ssid
printf 'Password (empty for an open network): '; stty -echo; read -r pass; stty echo; echo
esc() { printf '%s' "$1" | sed 's/[\;,:"]/\\&/g'; }
if [ -n "$pass" ]; then
  qrencode -t ANSIUTF8 "WIFI:T:WPA;S:$(esc "$ssid");P:$(esc "$pass");;"
else
  qrencode -t ANSIUTF8 "WIFI:T:nopass;S:$(esc "$ssid");;"
fi

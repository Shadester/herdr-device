#!/bin/sh
# Push a firmware build to the device over the LAN.
# usage: tools/ota.sh <device-ip> <token shown on the device footer> [firmware.bin]
set -e
bin="${3:-build/wavesharedevice_idf.bin}"
curl --fail-with-body --max-time 120 --data-binary "@$bin" -H "X-Token: $2" "http://$1:8080/ota"

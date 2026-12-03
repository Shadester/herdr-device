#!/bin/sh
# Send the Heeler pairing code to the device instead of scanning its dense QR.
# On the Mac: herdr plugin action invoke heeler.pair, press c (copy pairing code), then:
# usage: tools/pair.sh <device-ip> <token shown on the device footer>   (reads the clipboard)
pbpaste | curl --fail-with-body -sS --max-time 20 --data-binary @- -H "X-Token: $2" "http://$1:8080/pair"

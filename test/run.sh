#!/bin/sh
# Host tests: UI logic in C, bridge selftest in Python (both Pythons, the Mac runs the system 3.9).
set -e
cd "$(dirname "$0")/.."
out=$(mktemp -d)
cc -Wall -Wextra -Werror -fsanitize=address,undefined -Icomponents/ui test/test_ui_logic.c components/ui/ui_logic.c -o "$out/t"
cc -Wall -Wextra -Werror -fsanitize=address,undefined -Icomponents/wifi test/test_wifi_qr.c components/wifi/wifi_qr.c -o "$out/w"
"$out/w"
"$out/t"
for py in python3 /usr/bin/python3; do
    [ -x "$(command -v $py)" ] && $py bridge/herdr_device.py --selftest
done
rm -rf "$out"

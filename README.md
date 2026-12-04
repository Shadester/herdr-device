# herdr-device

A desk status panel for [herdr](https://herdr.dev) agents, built on the [Waveshare ESP32-S3-Touch-LCD-3.5-C](https://docs.waveshare.com/ESP32-S3-Touch-LCD-3.5) (ESP-IDF 5.5, LVGL 9).

<img src="docs/screenshot.png" alt="Agent list, dark theme" width="400"> <img src="docs/screenshot-light.png" alt="Agent list, light theme" width="400">

<img src="docs/screenshot-agent-dark.png" alt="One agent's screen, dark theme" width="400"> <img src="docs/screenshot-agent-light.png" alt="One agent's screen, light theme" width="400">

- Lists your herdr agents with their tab names and state (working, blocked, done, idle), including agents on your saved SSH machines (the machine name shows when more than one machine has agents).
- Shows Claude plan usage (5 h and 7 d) with the reset time of each window.
- Landscape layout (480x320). To turn it 180 degrees, flip the mirror flags in `main/main.c` (display and touch).
- The screen turns with the device (landscape either way up, or portrait) using the board's accelerometer. Pairing screens stay landscape.
- Tap an agent to see its screen (coloured, monospace). Tap options to answer a blocked prompt, including multi-select prompts with Next/Submit.
- A waiting queue and an alert bar show how long agents have been blocked.
- Dark and light theme follow the Mac's appearance (the bridge reports it). The backlight is 100% in dark and 60% in light (`BRIGHT_DARK` and `BRIGHT_LIGHT` in `components/ui/herdr_ui.c`).
- Each agent row shows its context fill (tokens and percent of a 1M window). The screen turns off with the Mac's display and wakes on touch or when an agent starts waiting. A short chime plays when an agent finishes.
- Opening a finished ("done") agent on the device marks it idle.

## How it works

The device pairs like the Heeler phone app. It scans the `heeler.pair` QR code with its camera, then SSHes to your Mac (Remote Login must be on). It pins the Mac's Ed25519 host key and runs `bridge/herdr_device.py` inline over the SSH channel. Nothing is installed on the Mac. The bridge streams agent state and usage as JSON lines, and taps come back as key presses sent with `herdr agent send-keys`.

Wi-Fi credentials come from a Wi-Fi QR code scanned by the same camera.

## Requirements

- [Waveshare ESP32-S3-Touch-LCD-3.5-C](https://docs.waveshare.com/ESP32-S3-Touch-LCD-3.5) (the camera model)
- ESP-IDF v5.5.4
- A Mac running [herdr](https://herdr.dev) with the [Heeler](https://github.com/ZingerLittleBee/Heeler) herdr plugin installed (it shows the pairing QR and the usage cache), with Remote Login enabled
- `brew install qrencode` for the Wi-Fi QR helper

Install the Heeler plugin once (this is the Heeler iOS app's herdr plugin; you don't need the phone app):

```sh
herdr plugin install ZingerLittleBee/Heeler/plugin --ref main --yes
```

## Build and flash

```sh
. ~/esp/esp-idf-v5.5.4/export.sh
idf.py set-target esp32s3   # once
idf.py build
idf.py -p /dev/cu.usbmodem1101 flash monitor
```

Flashing replaces the factory firmware. Back it up first if you want to keep it (see `CLAUDE.md`).

## First boot

1. Run `tools/wifi_qr.sh` on the Mac and show the QR to the camera.
2. Run `herdr plugin action invoke heeler.pair`. The code expires after 2 minutes. Then either:
   - **Paste it (reliable):** press `c` in the popup to copy the pairing code, then run `tools/pair.sh <ip> <token>` (the footer shows both). The device takes it as if it had scanned it.
   - **Scan it:** the Heeler code is dense and the camera has fixed focus, so this is hard. Make the code big (Cmd+Plus in the popup), keep it inside the dashed box on screen and move back slowly.
3. Long-press the status text (top left) to forget Wi-Fi and the Mac and start over.

The device key is added to `~/.ssh/authorized_keys` with the comment `herdr-device`. Delete that line to revoke it.

## Updates over Wi-Fi

The footer shows `<ip>  ota:<token>`. Then:

```sh
tools/ota.sh <ip> <token>
```

There are two app slots with rollback. A new image is kept once Wi-Fi is up and it has run for 20 seconds. Otherwise the next reset rolls back.

Debug endpoints on the same port (token required): `GET /screen?t=<token>` returns the LCD as a PPM (add `&demo=1` for canned data with a masked footer, `&view=1` with it to open an agent's screen, and `&theme=light` or `&theme=dark` to pick the theme), `GET /beep?t=<token>` plays the chime, `GET /stats?t=<token>` shows heap, PSRAM and task stack headroom, `GET /frame?t=<token>` the last camera frame.

## Layout

- `bridge/herdr_device.py`: the Mac-side bridge (`--selftest` to check it)
- `main/`: the app: `main.c` (wiring), `supervisor.c` (Wi-Fi, pairing, bridge session), `debug_http.c`
- `components/`: `ui`, `board`, `audio`, `camera_scan`, `pairing`, `wifi`, `bridge_link`, `http_service`, `flash_task` (layers and APIs: `docs/architecture.md`)
- `test/run.sh`: host tests (UI logic and Wi-Fi QR parser in C with sanitizers, bridge selftest on both Pythons)
- `tools/`: `wifi_qr.sh`, `pair.sh`, `ota.sh`
- `docs/screenshot*.png`: made with `/screen?t=<token>&demo=1` (`&view=1` for the agent screen) (canned data, masked IP and token), converted to PNG
- `docs/architecture.md`: how it works (bridge, firmware, UI, lifecycle, memory)
- `CLAUDE.md`: hardware notes, pins and gotchas

## License

MIT. The bundled JetBrains Mono font is under the SIL Open Font License.

<div align="center">

# 🐑 herdr-device

**A desk status panel for [herdr](https://herdr.dev) agents.** See who is working, blocked or done, and answer prompts with a tap.

![ESP-IDF 5.5](https://img.shields.io/badge/ESP--IDF-5.5-e7352c?logo=espressif&logoColor=white)
![LVGL 9](https://img.shields.io/badge/LVGL-9-2b7bb9)
![Board](https://img.shields.io/badge/Waveshare-ESP32--S3--Touch--LCD--3.5--C-444)
![License: MIT](https://img.shields.io/badge/license-MIT-2ea44f)

<br>

<table>
  <tr>
    <td align="center"><img src="docs/screenshot.png" alt="Agent list, dark theme" width="400"><br><sub>Agent list · dark</sub></td>
    <td align="center"><img src="docs/screenshot-light.png" alt="Agent list, light theme" width="400"><br><sub>Agent list · light</sub></td>
  </tr>
  <tr>
    <td align="center"><img src="docs/screenshot-agent-dark.png" alt="One agent's screen, dark theme" width="400"><br><sub>One agent's screen · dark</sub></td>
    <td align="center"><img src="docs/screenshot-agent-light.png" alt="One agent's screen, light theme" width="400"><br><sub>One agent's screen · light</sub></td>
  </tr>
</table>

</div>

Built on the [Waveshare ESP32-S3-Touch-LCD-3.5-C](https://docs.waveshare.com/ESP32-S3-Touch-LCD-3.5) (ESP-IDF 5.5, LVGL 9).

## Features

- 📋 **Agent list** with tab names and state (working, blocked, done, idle), including agents on your saved SSH machines (see [Remote machines](#remote-machines)). Waiting agents come first, then done, then working, then idle.
- 📊 **Claude plan usage** (5 h and 7 d) with the reset time of each window.
- 🔄 **Auto-rotation**: the screen turns with the device (landscape either way up, or portrait) using the board's accelerometer. The pairing screens stay landscape.
- 👆 **Answer from the desk**: tap an agent to see its screen (coloured, monospace). Tap options to answer a blocked prompt, including multi-select prompts with Next/Submit.
- ⏱️ **Waiting queue and alert bar** show how long agents have been blocked.
- 🌗 **Dark and light theme** follow the Mac's appearance (the bridge reports it). The backlight is 100% in dark and 60% in light (`BRIGHT_DARK` and `BRIGHT_LIGHT` in `components/ui/herdr_ui.c`).
- 🧠 **Context fill** on each agent row (tokens and percent of an assumed 1M window). The screen turns off with the Mac's display and wakes on touch or when an agent starts waiting. Two sounds: a rising chime when an agent finishes working, and a falling pair of notes (twice) when an agent starts waiting for an answer. Tap the speaker icon (top right) to set the volume or mute (kept across reboots).
- ✅ Opening a finished ("done") agent on the device marks it idle.

## How it works

```mermaid
flowchart LR
    subgraph DEV["ESP32-S3 device"]
        UI["LVGL UI<br/>camera, speaker, accelerometer"]
    end
    subgraph MAC["Your Mac"]
        BR["bridge<br/>herdr_device.py"]
        H["herdr CLI<br/>list, read, send-keys"]
        L["Claude session logs<br/>and usage cache"]
    end
    UI <-->|"JSON lines over one SSH session"| BR
    BR --> H
    BR --> L
    H -.->|"--machine"| R["Saved SSH machines"]
```

The device pairs like the Heeler phone app. It scans the `heeler.pair` QR code with its camera, then SSHes to your Mac (Remote Login must be on). It pins the Mac's Ed25519 host key and runs `bridge/herdr_device.py` inline over the SSH channel. Nothing is installed on the Mac. The bridge streams agent state and usage as JSON lines, and taps come back as key presses sent with `herdr agent send-keys`.

Wi-Fi credentials come from a Wi-Fi QR code scanned by the same camera.

## Remote machines

Agents on the SSH machines you saved in herdr (`herdr machine list`) show up in the same list, so one screen covers all your machines.

- **Listing and answering:** the bridge asks each enabled saved machine for its agents with `herdr --machine <label> agent list` (refreshed every 3 s on background threads, so a slow or unreachable machine never stalls the others). Opening an agent and tapping its options work on the remote the same way, through `herdr --machine`.
- **Machine name on each row:** when every agent is local, no name is shown. When agents are mixed, or all remote, each row shows where it runs: `Local` for the Mac the device is paired with, or the machine's label.
- **Context size (tokens and percent):** herdr cannot read files or run commands on a saved machine, so the bridge runs a small script there over its own `ssh -o BatchMode=yes <target> python3 -` and reads the Claude session log tail. That needs a key login from the Mac to the machine. Without it the remote rows simply show no size. On the Mac:

  ```sh
  ssh-keygen -t ed25519 -N '' -f ~/.ssh/herdr_device
  ssh-copy-id -i ~/.ssh/herdr_device.pub <target>      # the "target" in `herdr machine list --json`
  ssh -o BatchMode=yes -i ~/.ssh/herdr_device <target> true && echo works
  ```

  The key has no passphrase because the bridge session has no ssh-agent. To revoke it, delete its line from `~/.ssh/authorized_keys` on the remote.
- The remote needs `python3` and Claude Code's session logs in `~/.claude/projects`. The list is capped at 12 rows.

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
   - **Paste it (reliable):** press `c` in the popup to copy the pairing code, then run `tools/pair.sh <ip> <token>` (the footer shows both; `<ip>` is the device's address). The device takes it as if it had scanned it. Run it in a terminal on the Mac itself, not over ssh: it reads that Mac's clipboard, and copying anything else in between replaces the code.
   - **Scan it:** the Heeler code is dense and the camera has fixed focus, so this is hard. Make the code big (Cmd+Plus in the popup), keep it inside the dashed box on screen and move back slowly.
3. Long-press the status text (top left) to forget Wi-Fi and the Mac and start over.

The device remembers the Mac by the addresses in the pairing code. If the Mac gets a new address (router DHCP, after a reboot) and the status stays `offline` with a connect timeout, pair again, or give the Mac a fixed address in your router.

The device key is added to `~/.ssh/authorized_keys` with the comment `herdr-device`. Delete that line to revoke it.

## Updates over Wi-Fi

The footer shows `<ip>  ota:<token>`. Then:

```sh
tools/ota.sh <ip> <token>
```

There are two app slots with rollback. A new image is kept once Wi-Fi is up and it has run for 20 seconds. Otherwise the next reset rolls back.

Debug endpoints on the same port (token required): `GET /screen?t=<token>` returns the LCD as a PPM (add `&demo=1` for canned data with a masked footer, `&view=1` with it to open an agent's screen, `&multi=1` for the machine names, `&theme=light` or `&theme=dark` to pick the theme, and `&rot=0..3` to force a rotation, with `&hold=<seconds>`, default 30, before the sensor takes over again), `GET /beep?t=<token>` plays the chime (`&kind=wait` the waiting alert), `GET /stats?t=<token>` shows the raw accelerometer values, heap, PSRAM and task stack headroom, `GET /frame?t=<token>` the last camera frame.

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

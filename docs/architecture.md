# How herdr-device works

A small status panel for [herdr](https://herdr.dev) agents. The device (ESP32-S3 with a 3.5" touch screen) shows the agents' state and Claude usage, and lets you answer blocked prompts by tapping. All of herdr and Claude lives on your Mac; the device only draws and sends taps.

```
 ESP32-S3 device                              Mac
 +--------------------------+                 +-----------------------------------+
 | LVGL UI  <-- JSON lines --+--- SSH ---------+-- python3 herdr_device.py (bridge) |
 | taps     --- JSON lines --+--- (one session)+--> herdr CLI: list, read, send-keys|
 +--------------------------+                 |    Claude session logs, usage cache|
   Wi-Fi, OTA, camera, speaker                 +-----------------------------------+
```

## The bridge (Mac side)

`bridge/herdr_device.py` is one Python file (stdlib only, runs on the system Python 3.9). It is not installed on the Mac. The device logs in over SSH and sends the script as the command (it is embedded in the firmware, base64 on the command line, run by `/usr/bin/python3`). The script then keeps running on that one SSH session until the session ends.

Every second it prints one JSON line:

```json
{"agents":[{"id","title","status","ctx","ctx_pct"}], "view":{...}|null,
 "usage":{"h5","d7","h5_reset","d7_reset"}|null, "asleep":bool, "dark":bool, "error"?:str}
```

- **agents**: from `herdr` (tab name, state: working, blocked, done, idle). `ctx` and `ctx_pct` come from the newest assistant message in the Claude session log (input plus cache tokens, over a 1M window). A "done" agent the device has opened is reported as "idle".
- **view**: only for the agent the device is watching: its screen as colour runs, and for blocked prompts the question and numbered options.
- **usage**: Claude 5h and 7d limits and reset times, from the Heeler plugin's usage cache (refreshed every 5 minutes).
- **asleep**: the Mac's display is asleep (CoreGraphics). **dark**: the Mac is in Dark mode (`defaults read -g AppleInterfaceStyle`).

The device sends back small JSON lines: `{"watch":"<id>"}` or `{"watch":null}` to choose which agent's screen to stream, and `{"id","key"}` for a tap, which the bridge runs as `herdr agent send-keys`.

The line also acts as a heartbeat: if the device hears nothing for 6 s it drops the session, waits 5 s and reconnects (sending the script again).

`python3 bridge/herdr_device.py` prints the lines; `--selftest` checks the parsers.

## Firmware layers

```
main/        app: wiring and the behaviour of the device
  main.c       app_main: board, camera, audio, UI, then network; wires the UI hooks
  net.c        Wi-Fi, the SSH run loop (ssh task, PSRAM stack), forget, OTA validation, herdr_flash_run
  pair.c       Heeler pairing code decode, enrollment, NVS (Mac host key, device key)
  scan.c       OV5640 camera and QR decode (quirc)
  ota.c        HTTP server :8080: /ota /pair /screen /frame /beep /stats (token required)
  beep.c       ES8311 audio and the chime
  herdr.h      the app-level API between those files
components/ui/      status panel UI; knows nothing about the network or audio
  ui.h         public API and ui_hooks_t (send_key, forget, chime), set by main.c
  herdr_ui.c   frame (header, usage meters, footer), theme, backlight rule, bridge line handling
  ui_agents.c  agent list, one agent's screen (tail or option cards), action bar
  ui_pair.c    pairing screen with the camera preview
  ui_widgets.c, ui_common.h   palette-aware widgets, shared declarations (internal)
  ui_logic.c   decisions without LVGL: waiting time, chime trigger, option parsing, backlight rule, hash
components/board/   Waveshare ESP32-S3-Touch-LCD-3.5-C bring-up
  board.h      pins and sizes, board_init, board_backlight, board_brightness
  board.c      backlight (LEDC), I2C bus, LCD reset via expander, ST7796, FT6336, LVGL port
```

Dependencies point down: main uses ui and board; ui uses board; board uses only drivers. The UI reaches the network and speaker only through the hooks main.c passes to `herdr_ui_start`, so it can be changed or tested without them. Each component declares its managed dependencies in its own `idf_component.yml`.

## Lifecycle

1. **Boot**: hardware init, LVGL, UI. If there is no Wi-Fi in NVS, the camera scans a Wi-Fi QR (`tools/wifi_qr.sh`).
2. **Pairing**: with Wi-Fi up and no Mac stored, the device waits for a Heeler pairing code (scanned, or pasted with `tools/pair.sh`). It generates an Ed25519 device key, enrolls it in `~/.ssh/authorized_keys`, and pins the Mac's host key.
3. **Run**: the `ssh` task connects, starts the bridge and feeds each line to `herdr_ui_on_line`, which updates the screen. Taps are queued and written back. On disconnect it retries.
4. **Forget**: long-press the status text (top left) and choose pairing only, or Wi-Fi and pairing.

## UI

- Each bridge line is parsed in `herdr_ui_on_line` (any task, takes the LVGL lock). It sets the theme, usage meters, waiting alert and backlight inputs, then hashes what shows in the body. The body is rebuilt only when the hash changes.
- The list shows blocked agents first (red, with "waiting Nm"), then the rest, each with context tokens and fill.
- Tapping a row opens that agent: a blocked prompt becomes tappable option cards (multi-select with Next); otherwise the coloured screen tail in a monospace font. The tail keeps your scroll position unless you were at the bottom.
- Theme follows the Mac (dark or light); backlight is 100% dark, 60% light, and follows the Mac's display sleep (a touch or a newly blocked agent wakes it for 30 s; with no recent line it stays on).
- A chime plays when an agent goes from working to done.

## Memory and tasks

Internal RAM (about 340 KB usable) is the limit, not PSRAM (8 MB) or flash. Wi-Fi/lwIP buffers, LVGL's heap and mallocs over 4 KB go to PSRAM; DMA buffers and stacks of tasks that touch flash stay internal. The `ssh` and `qr` tasks have PSRAM stacks, so they must never write flash: use `herdr_flash_run`. Cross-task flags are C11 atomics. `GET /stats` shows heap and task stack headroom.

## OTA and rollback

Two 3 MB app slots with rollback. A new image is marked valid only after Wi-Fi is up and it has run 20 s; otherwise the next reset reverts. Changing the partition table needs a USB flash. See `README.md` for `tools/ota.sh`.

## Tests

`test/run.sh`: the UI logic in C (`test/test_ui_logic.c`, against `components/ui/ui_logic.c`, built with ASan/UBSan on the host) and the bridge `--selftest` on both Pythons. Firmware, camera and UI drawing are checked on the device (`/screen?demo=1&theme=light|dark` renders canned data without a bridge).

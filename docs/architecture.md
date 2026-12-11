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
{"agents":[{"id","title","status","ctx","ctx_pct","mach"}], "multi":bool, "view":{...}|null,
 "usage":{"h5","d7","h5_reset","d7_reset"}|null, "asleep":bool, "dark":bool, "error"?:str}
```

- **agents**: from `herdr` (tab name, state: working, blocked, done, idle). `ctx` and `ctx_pct` come from the newest assistant message in the Claude session log (input plus cache tokens, over a 1M window). A "done" agent the device has opened is reported as "idle".
- **view**: only for the agent the device is watching: its screen as colour runs, and for blocked prompts the question and numbered options.
- **usage**: Claude 5h and 7d limits and reset times, from the Heeler plugin's usage cache (refreshed every 5 minutes).
- **asleep**: the Mac's display is asleep (CoreGraphics). **dark**: the Mac is in Dark mode (`defaults read -g AppleInterfaceStyle`).

Agents on the Mac's saved SSH machines (`herdr machine list`) are listed too: background threads poll each with `herdr --machine <name> agent list`. Their ids are `r<N>:<pane>` so they stay unique, `mach` is the machine name (`Local` for this Mac), and their context size is read on that machine: herdr cannot run a command or read a file there, so the bridge runs a small script over `ssh -o BatchMode=yes <target>` (target from `herdr machine list --json`, one kept-open connection per machine, every 10 s). If the Mac cannot ssh there without a password prompt, those rows simply show no size. Setup: `ssh-keygen -t ed25519 -N '' -f ~/.ssh/herdr_device` on the Mac, then `ssh-copy-id -i ~/.ssh/herdr_device.pub <target>`; the bridge uses that key when the file exists. `multi` is true when any remote agent is listed; the device then shows the machine name on every row, and hides it when all agents are local.

The device sends back small JSON lines: `{"watch":"<id>"}` or `{"watch":null}` to choose which agent's screen to stream, and `{"id","key"}` for a tap, which the bridge runs as `herdr agent send-keys`.

The line also acts as a heartbeat: if the device hears nothing for 15 s it drops the session, waits 5 s and reconnects (sending the script again).

`python3 bridge/herdr_device.py` prints the lines; `--selftest` checks the parsers.

## Firmware layers

Each box is an ESP-IDF component in `components/` (except `main`), with its own `CMakeLists.txt`, public header and managed dependencies. Dependencies point down only; nothing in `components/` includes anything from `main/`.

```
 main/            the app: wiring and behaviour over time
 +-----------------------------------------------------------------------------------------+
 | main.c         app_main: starts things and wires the hooks below                         |
 | supervisor.c   Wi-Fi -> pairing -> bridge session, forever; forget requests; OTA validation |
 | debug_http.c   /screen /frame /pair /beep /stats (each reaches into a different module)   |
 +-----------------------------------------------------------------------------------------+
        |            |            |             |            |          |
      ui          bridge_link   pairing       camera_scan   wifi     http_service   audio
 panel UI       SSH session    decode +       OV5640 + QR   station  :8080, token,  ES8311
 (LVGL)         to the bridge  enroll (libssh)               + NVS    /ota           chime
        |            |            |             |            |          |            |
        +------------+------------+------+------+------------+----------+------------+
                                          |
                                     flash_task    board
                         flash writes off PSRAM    pins, display, touch, backlight, I2C,
                         stacks (NVS, OTA state)   AXP2101 power rails, camera pins
```

| Component | Public API | Job |
|---|---|---|
| `board` | `board_init`, `board_backlight`, `board_brightness`, `board_power_*`, pins | Waveshare ESP32-S3-Touch-LCD-3.5-C bring-up |
| `flash_task` | `flash_run` | Run flash work on an internal-stack task (NVS, OTA state) |
| `ui` | `herdr_ui_*`, `ui_hooks_t` | Status panel. Calls out only through the hooks |
| `audio` | `audio_init`, `audio_chime`, `audio_status` | Speaker chime |
| `camera_scan` | `scan_code`, `scan_inject`, `scan_set_observer` | Camera and QR decode. Preview and aiming hints go to an observer |
| `pairing` | `pair_decode`, `pair_enroll`, `pair_connect`, `pair_load`, `pair_clear` | Heeler pairing code, enrollment, the saved Mac (host key pin, device key) |
| `wifi` | `wifi_start`, `wifi_load/apply/save/forget`, `wifi_wait_up`, `wifi_qr_parse` | Wi-Fi station with saved credentials |
| `bridge_link` | `link_init`, `link_run`, `link_send_key` | One SSH exec channel running the bridge; lines out, taps in. Embeds the bridge script |
| `http_service` | `http_service_start/add/auth/mark_valid` | HTTP server with token auth, `POST /ota`, endpoint registration |

The UI's outward calls (send a key, forget the Mac, chime) are hooks that `main.c` fills in; the camera scanner's preview sink is an observer; the bridge link reports lines and status through hooks. So the UI can be changed or tested without the network or speaker, and the network code never includes the UI. Pure logic is separated so it runs on the host: `ui_logic.c` (waiting time, chime trigger, option parsing, backlight rule, change hash) and `wifi_qr.c` (Wi-Fi QR parsing).

## Lifecycle

1. **Boot** (`main.c`): storage, board, audio, UI, then the supervisor. If there is no Wi-Fi in NVS, the camera scans a Wi-Fi QR (`tools/wifi_qr.sh`).
2. **Pairing**: with Wi-Fi up and no Mac stored, the device waits for a Heeler pairing code (scanned, or pasted with `tools/pair.sh`). It generates an Ed25519 device key, enrolls it in `~/.ssh/authorized_keys`, and pins the Mac's host key.
3. **Run**: the `ssh` task connects, starts the bridge and feeds each line to `herdr_ui_on_line`, which updates the screen. Taps are queued and written back. On disconnect it retries.
4. **Forget**: long-press the status text (top left) and choose pairing only, or Wi-Fi and pairing.

## UI

- Each bridge line is parsed in `herdr_ui_on_line` (any task, takes the LVGL lock). It sets the theme, usage meters, waiting alert and backlight inputs, then hashes what shows in the body. The body is rebuilt only when the hash changes.
- The list shows blocked agents first (red, with "waiting Nm"), then the rest, each with context tokens and fill.
- Tapping a row opens that agent: a blocked prompt becomes tappable option cards (multi-select with Next); otherwise the coloured screen tail in a monospace font. The tail keeps your scroll position unless you were at the bottom.
- Theme follows the Mac (dark or light); backlight is 100% dark, 60% light, and follows the Mac's display sleep (a touch or a newly blocked agent wakes it for 30 s; with no line from the bridge it stays on for 2 minutes so a problem is seen, then turns off, since the Mac is most likely asleep; pairing screens never turn off).
- A chime plays when an agent goes from working to done.

## Memory and tasks

Internal RAM (about 340 KB usable) is the limit, not PSRAM (8 MB) or flash. Wi-Fi/lwIP buffers, LVGL's heap and mallocs over 4 KB go to PSRAM; DMA buffers and stacks of tasks that touch flash stay internal. The `ssh` and `qr` tasks have PSRAM stacks, so they must never write flash: use `flash_run`. Cross-task flags are C11 atomics. `GET /stats` shows heap and task stack headroom.

## OTA and rollback

Two 3 MB app slots with rollback. A new image is marked valid only after Wi-Fi is up and it has run 20 s; otherwise the next reset reverts. Changing the partition table needs a USB flash. See `README.md` for `tools/ota.sh`.

## Tests

`test/run.sh`: the UI logic and the Wi-Fi QR parser in C (`test/test_ui_logic.c`, `test/test_wifi_qr.c`, built with ASan/UBSan on the host) and the bridge `--selftest` on both Pythons. Firmware, camera and UI drawing are checked on the device (`/screen?demo=1&theme=light|dark` renders canned data without a bridge).

## Rotation

`board` reads the QMI8658 accelerometer (`board_accel`) and turns the display (`board_set_rotation`, 0 and 2 landscape, 1 and 3 portrait): the port swaps and mirrors the panel and LVGL rotates the touch points itself, so the touch driver keeps its base landscape setup. `herdr_ui.c` polls it every 200 ms; `ui_orient_step` (host-tested) picks the orientation with hysteresis. A rotation rebuilds the whole screen, so sizes come from `SCR_W`/`SCR_H` (runtime). The pairing screens stay landscape: they block rotation, and starting one turns a portrait screen back. `/screen?rot=0..3[&hold=<s>]` forces a rotation (default 30 s), `/stats` shows the raw `accel` values.

## Volume

The speaker icon (top right of the header) opens a volume screen with a slider, a mute switch and OK. The UI reaches audio through two hooks (`set_volume`, `get_volume`, wired in `main.c`). Slider and switch apply at once (releasing the slider plays the chime as a preview); OK saves volume and mute to NVS (`"herdr"`: `vol`, `mute`) through `flash_run`. Mute is checked in `audio_chime`, since the codec's volume 0 is still -50 dB. A theme or rotation rebuild closes the screen without saving. `/screen?...&vol=1` captures it.

## Sounds

`ui_chime_update` (host-tested) decides per bridge line: working to done gives the chime (`chime` hook), any status to blocked gives the waiting alert (`alert` hook). First sight of an agent never sounds, and a status that stays the same does not repeat. Both go through `audio` (`audio_chime`, `audio_alert`) and are silenced by mute.

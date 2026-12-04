# CLAUDE.md

ESP-IDF + LVGL 9 app for the Waveshare ESP32-S3-Touch-LCD-3.5-C. Hardware notes and Arduino probes live in the sibling repo `../wavesharedevice`.

## Build

- ESP-IDF **v5.5.4** at `~/esp/esp-idf-v5.5.4` (not on PATH). Activate: `. ~/esp/esp-idf-v5.5.4/export.sh`. Needed: esp32-camera shares the I2C bus via the new driver, which conflicts on 5.3.3. (`~/esp/esp-idf` is still 5.3.3, unused.)
- `idf.py set-target esp32s3` (once), `idf.py build`
- Flash and monitor: `idf.py -p /dev/cu.usbmodem1101 flash monitor`
- Flash fails? Hold BOOT, tap RESET, or unplug USB for 5 s (a crash-looping image blocks esptool).
- Never write flash (NVS reads/writes, OTA state) from the PSRAM-stack SSH task: use `flash_run` (`components/flash_task`).
- Changed `sdkconfig.defaults`? Delete `sdkconfig` so it regenerates.
- Managed components in `main/idf_component.yml`. Commit `dependencies.lock`.

- IDF 5.5.4 Python env exists only for python3.14 (system python3 is 3.15, `export.sh` fails). Put 3.14 first on PATH: `mkdir -p /tmp/py14 && ln -sf /opt/homebrew/bin/python3.14 /tmp/py14/python3 && ln -sf /opt/homebrew/bin/python3.14 /tmp/py14/python && export PATH=/tmp/py14:$PATH`, then source `export.sh` (not piped, or env is lost).

## herdr status panel

Paired like a Heeler phone: the device SSHes to the Mac (Remote Login must be on), pinned to the Mac's Ed25519 host key, and runs `bridge/herdr_device.py` inline over the channel (embedded in firmware, base64 on the command line, run by `/usr/bin/python3`; nothing installed on the Mac). The bridge streams herdr agent state plus Claude 5h/7d limits (Heeler plugin's usage cache) as JSON lines; taps come back as `{"id","key"}` -> `herdr agent send-keys`.

Firmware: `main/` is the app (`supervisor.c` runs Wi-Fi, pairing and the bridge session; `debug_http.c`; `main.c` wires the hooks). Everything else is a component in `components/`: `ui`, `board`, `audio`, `camera_scan`, `pairing`, `wifi`, `bridge_link`, `http_service`, `flash_task`. Layers and APIs: `docs/architecture.md`.

First boot, no config:
1. Wi-Fi: run `tools/wifi_qr.sh` on the Mac (asks for SSID and password, prints a QR; needs `brew install qrencode`) and show it to the camera. iOS can't make Wi-Fi QR codes itself.
2. Pairing: `herdr plugin action invoke heeler.pair`, show that QR to the camera (code expires in 2 min). Device key is added to `~/.ssh/authorized_keys` (comment `herdr-device`); delete that line to revoke.
3. Long-press the status text (top left) to forget Wi-Fi and the Mac and start over.

OTA: footer shows `<ip>  ota:<token>`. `tools/ota.sh <ip> <token>` uploads `build/wavesharedevice_idf.bin` (POST :8080/ota). Two 3 MB app slots, rollback enabled: a new image must reach "live" once or it reverts on reset. Changing the partition table needs a USB flash.

Host tests: `test/run.sh` (UI logic in C with ASan/UBSan, plus the bridge selftest). Run it before committing UI logic or bridge changes.

Test the bridge: `python3 bridge/herdr_device.py --selftest` (also under `/usr/bin/python3` 3.9), or run it to see the JSON lines.

## Device (probed over USB with esptool)

- Chip: ESP32-S3 (QFN56) rev v0.2, dual core 240MHz, Wi-Fi + BT 5 LE
- Flash: 16MB, PSRAM: 8MB OPI, crystal 40MHz
- USB: native USB-Serial/JTAG, VID `0x303A` PID `0x1001`
- Port (macOS): `/dev/cu.usbmodem1101`
- Board: Waveshare ESP32-S3-Touch-LCD-3.5-C (SKU 30934). "-C" = Camera model, onboard OV5640. In a black case. Revision V1/V2 unknown (same software for both).
- No battery installed (AXP2101 reports none, USB powered only).

## Hardware

- Display: 3.5" IPS 320x480, ST7796 over SPI
- Touch: FT6336 capacitive, I2C `0x38`, polled, no INT/RST GPIO (FT5x06-compatible)
- I/O expander: TCA9554 at I2C `0x20`. LCD reset is expander pin 1 (not a GPIO). Toggle high-low-high (10ms, 10ms, 200ms). LCD Wizard claims pin 0, Waveshare demo uses pin 1. Check schematic if reset fails.
- Power AXP2101, IMU QMI8658, RTC PCF85063, audio ES8311 (mic + speaker header), microSD (1-bit), buttons BOOT/RESET/PWR.

### Pins (from Waveshare Arduino demos, not verified against schematic)

| Signal | GPIO |
|---|---|
| LCD SCLK / MOSI / MISO | 5 / 1 / 2 |
| LCD DC | 3 |
| LCD CS | none (-1) |
| LCD RST | none (-1), TCA9554 pin 1 |
| LCD backlight | 6 |
| I2C SDA / SCL | 8 / 7 |
| microSD CLK / CMD / D0 | 11 / 10 / 9 |
| Audio MCLK / BCLK / LRCK / DOUT / DIN | 12 / 13 / 15 / 16 / 14 (DIN/DOUT labels look swapped, check) |
| Camera XCLK / SIOD / SIOC | 38 / 8 / 7 |
| Camera D0-D7 | 45, 47, 48, 46, 42, 40, 39, 21 |
| Camera VSYNC / HREF / PCLK | 17 / 18 / 41 |

Shared I2C bus (8/7): TCA9554, FT6336, AXP2101, QMI8658, PCF85063, ES8311, camera SCCB.
AXP2101 init for camera: VBUS min 4.36V, max 1500mA, BLDO1 1500mV, BLDO2 2800mV, enable both.
Header: 2x16. GPIO 19/20 are USB D-/D+, GPIO 0 is BOOT strapping. 9-11 are SD, 17/18/21/38-42/45-48 are camera.

### Gotchas (community, from Clawdmeter PR #305, unverified on our unit)

- ST7796 needs SPI mode 0.
- First I2C transaction after bus init can fail. Retry expander writes.

## Device state

- Device currently runs **Rouse** v2.0.1 (closed-source alarm clock, https://rouseclock.com/). **Flashing this app erases it.**
- Full flash backup in the sibling repo: `../wavesharedevice/backup/factory_16MB.bin` (gitignored, contains Wi-Fi credentials, never upload or commit). Rouse can also be reinstalled from its website.
- Backup/restore must use `--no-stub` (default stub flasher fails near offset 0x36000):
  - `esptool --port /dev/cu.usbmodem1101 --no-stub read-flash 0 0x1000000 backup.bin` (~5 min)
  - `esptool --port /dev/cu.usbmodem1101 --no-stub write-flash 0 ../wavesharedevice/backup/factory_16MB.bin` (~5 min)
  - esptool: `~/Library/Arduino15/packages/esp32/tools/esptool_py/*/esptool`, or the one from the activated IDF.

## References

- Waveshare repo (ESP-IDF + Arduino examples, LVGL 8.4): https://github.com/waveshareteam/ESP32-S3-Touch-LCD-3.5
- Docs: https://docs.waveshare.com/ESP32-S3-Touch-LCD-3.5
- Resources and schematics V1/V2: https://docs.waveshare.com/ESP32-S3-Touch-LCD-3.5/Resources-And-Documents
- Community -C sketches: https://github.com/atrociouslyterrific/esp32-s3-touch-lcd-3.5c
- Datasheets: [ST7796S](https://files.waveshare.com/wiki/common/ST7796S_Datasheet.pdf), [FT6336U](https://files.waveshare.com/wiki/common/FT6336U_Datasheet.pdf), [AXP2101](https://files.waveshare.com/wiki/common/X-power-AXP2101_SWcharge_V1.0.pdf), [ES8311](https://files.waveshare.com/wiki/common/ES8311.DS.pdf), [QMI8658](https://files.waveshare.com/wiki/common/QMI8658C.pdf), [PCF85063](https://files.waveshare.com/wiki/common/PCF85063A.pdf), [ESP32-S3](https://documentation.espressif.com/esp32-s3_datasheet_en.pdf)
- Not this board: the 3.5B uses an AXS15231B QSPI display, different drivers.

## Rules

- Never push to a remote without explicit permission.

## Memory

- **Internal RAM is the limit, not PSRAM.** Of the chip's 512 KB SRAM about 340 KB is usable; PSRAM (8 MB) and flash (1.95 MB image in a 3 MB slot) have plenty of room. Wi-Fi/lwIP buffers, LVGL's heap and any malloc over 4 KB go to PSRAM (`SPIRAM_TRY_ALLOCATE_WIFI_LWIP`, `SPIRAM_MALLOC_ALWAYSINTERNAL=4096`, LVGL on the system heap). Keep DMA buffers and task stacks that touch flash in internal RAM.
- Measure with `curl "http://<ip>:8080/stats?t=<token>"`: heap (internal, DMA, PSRAM), minimum free ever, largest free block, and free stack bytes per task. Baseline at idle, live: internal free about 80 KB, low-water mark about 78 KB, LVGL task 3.5 KB and httpd 5 KB free.
- The new-image validation waits for Wi-Fi, so an image that boots but cannot get online rolls back on the next reset.

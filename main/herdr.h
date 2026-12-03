#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "driver/i2c_master.h"

// UI (herdr_ui.c)
void herdr_ui_start(void);                  // call with LVGL lock held
void herdr_ui_on_line(const char *json);    // one bridge line; any task
void herdr_ui_set_conn(const char *text);   // "wifi...", "ssh...", "live", "offline"
void herdr_ui_pairing(const char *hint);    // camera preview + hint text; NULL hides it
void herdr_ui_scan_status(const char *text);  // aiming hint under the camera preview
void herdr_ui_set_info(const char *text);   // footer line (IP, OTA token)
void herdr_ui_preview(const uint8_t *gray, int w, int h);  // 160x120 grayscale frame

void herdr_backlight(bool on);
void herdr_brightness(int pct);
void beep_init(i2c_master_bus_handle_t bus);  // beep.c
void beep_done(void);
const char *beep_status(void);              // result of the last chime, for /beep                       // beep.c: short chime, any task              // main.c

// Flash writes (NVS, OTA state) must not run on the PSRAM-stack SSH task: run fn on a short-lived
// internal-stack task and wait for it. (net.c)
void herdr_flash_run(void (*fn)(void *), void *arg);

// OTA (ota.c)
void herdr_ota_start(const char *ip);      // HTTP push endpoint; shows ip + token in the footer

// Network (net.c)
void herdr_net_start(void);
void herdr_net_unpair(bool wifi_too);       // forget the Mac (and Wi-Fi), go back to pairing
void herdr_net_send_key(const char *id, const char *key);  // queued, dropped if full
uint16_t *herdr_ui_screenshot(int *w, int *h);  // RGB565 snapshot of the screen (PSRAM); free with heap_caps_free


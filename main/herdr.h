#pragma once
#include <stdbool.h>
#include <stdint.h>

#include "driver/i2c_master.h"

// Audio (beep.c)
void beep_init(i2c_master_bus_handle_t bus);
void beep_done(void);                       // short chime, any task
const char *beep_status(void);              // result of the last chime, for /beep

// Flash writes (NVS, OTA state) must not run on the PSRAM-stack SSH task: run fn on a short-lived
// internal-stack task and wait for it. (net.c)
void herdr_flash_run(void (*fn)(void *), void *arg);

// OTA (ota.c)
void herdr_ota_start(const char *ip);      // HTTP push endpoint; shows ip + token in the footer

// Network (net.c)
void herdr_net_start(void);
void herdr_net_unpair(bool wifi_too);       // forget the Mac (and Wi-Fi), go back to pairing
void herdr_net_send_key(const char *id, const char *key);  // queued, dropped if full


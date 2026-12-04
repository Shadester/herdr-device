// Wi-Fi station: credentials in NVS, auto-reconnect, a "link is up" wait. Knows nothing about the UI.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char ssid[33];
    char pass[65];
} wifi_creds_t;

// Start the stack; connects with the saved credentials, if any. on_ip(ip) runs from the event task each
// time the link gets an address. Call once, after nvs_flash_init.
void wifi_start(void (*on_ip)(const char *ip));
bool wifi_load(wifi_creds_t *w);          // saved credentials; false if none
void wifi_apply(const wifi_creds_t *w);   // connect now (not saved yet)
void wifi_save(const wifi_creds_t *w);
void wifi_forget(void);                   // disconnect and erase the saved credentials
bool wifi_wait_up(uint32_t timeout_ms);   // block until the link has an address; UINT32_MAX = forever

// Parse a Wi-Fi QR: WIFI:T:WPA;S:<ssid>;P:<pass>;;  (\ escapes ; , : " and \). false if not one.
bool wifi_qr_parse(const char *qr, wifi_creds_t *w);

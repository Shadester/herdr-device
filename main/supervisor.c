// The device's behaviour over time: get Wi-Fi (scan a Wi-Fi QR if none is saved), get paired (scan or
// paste the Heeler code if no Mac is saved), then keep a bridge session open to the Mac. Also owns
// "forget" requests from the UI and the OTA validation timer. Runs in one PSRAM-stack task (the SSH
// handshake needs a big stack and internal RAM is needed for the camera), so flash access goes through
// flash_run inside the wifi and pairing modules.
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>

#include "esp_heap_caps.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "libssh/libssh.h"

#include "app.h"
#include "bridge_link.h"
#include "camera_scan.h"
#include "http_service.h"
#include "pairing.h"
#include "ui.h"
#include "wifi.h"

static atomic_int forget_req;  // 0 none, 1 forget the Mac, 2 forget the Mac and Wi-Fi; set by the UI task

// No Wi-Fi saved: scan a WIFI: QR, save it, and check it connects.
static void wifi_provision(void)
{
    char code[3072];
    for (;;) {
        herdr_ui_set_conn("set up Wi-Fi");
        herdr_ui_pairing("Show a Wi-Fi QR code to the camera.\nMac: tools/wifi_qr.sh");
        if (!scan_code(code, sizeof(code))) {
            vTaskDelay(pdMS_TO_TICKS(3000));
            continue;
        }
        wifi_creds_t w;
        if (!wifi_qr_parse(code, &w)) continue;  // maybe the pairing QR: ignore
        herdr_ui_pairing(NULL);
        herdr_ui_set_conn("wifi...");
        wifi_apply(&w);
        if (wifi_wait_up(30000)) {
            wifi_save(&w);
            return;
        }
        wifi_forget();  // wrong password or SSID: scan again
        herdr_ui_set_conn("Wi-Fi failed");
        vTaskDelay(pdMS_TO_TICKS(3000));
    }
}

// Scan the heeler.pair QR until enrollment succeeds.
static void pair_until_done(pair_cfg_t *cfg)
{
    char code[3072];
    for (;;) {
        herdr_ui_set_conn("scan pairing QR");
        herdr_ui_pairing("Run on the Mac:\nherdr plugin action invoke heeler.pair\nScan the QR, or press c to copy the\ncode and run tools/pair.sh <ip> <token>");
        if (!scan_code(code, sizeof(code))) {
            vTaskDelay(pdMS_TO_TICKS(3000));
            continue;
        }
        pair_code_t pc;
        const char *derr = NULL;
        char err[48] = "";
        if (!pair_decode(code, &pc, &derr)) {
            herdr_ui_set_conn(derr);
        } else {
            herdr_ui_set_conn("pairing...");
            if (pair_enroll(&pc, cfg, err, sizeof(err))) {
                herdr_ui_pairing(NULL);
                return;
            }
            herdr_ui_set_conn(err);
        }
        vTaskDelay(pdMS_TO_TICKS(4000));
    }
}

static bool forget_requested(void)
{
    return forget_req != 0;
}

static void supervisor_task(void *arg)
{
    char *line = malloc(LINK_LINE_MAX);
    assert(line);
    ssh_init();
    static pair_cfg_t cfg;
    for (;;) {
        wifi_creds_t w;
        if (!wifi_load(&w)) wifi_provision();
        herdr_ui_set_conn("wifi...");
        wifi_wait_up(UINT32_MAX);
        if (!pair_load(&cfg)) pair_until_done(&cfg);
        link_run(&cfg, line, forget_requested);
        if (forget_req) {
            if (forget_req == 2) wifi_forget();
            forget_req = 0;
            pair_clear();
            continue;
        }
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

void supervisor_forget(bool wifi_too)
{
    forget_req = wifi_too ? 2 : 1;
}

// Keep a new image only once it has a Wi-Fi link and has run 20 s. An image that boots but cannot get
// online stays "pending", so the next reset rolls back to the previous one (USB serial is not always
// reachable). Crash loops revert the same way.
static void valid_timer_task(void *arg)
{
    wifi_wait_up(UINT32_MAX);
    vTaskDelay(pdMS_TO_TICKS(20000));
    http_service_mark_valid();
    vTaskDelete(NULL);
}

// The link has an address: serve OTA and the debug endpoints, show the address and token on the footer.
static void on_ip(const char *ip)
{
    const char *token = http_service_start(herdr_ui_set_conn);
    char footer[64];
    snprintf(footer, sizeof(footer), "%s  ota:%s", ip, token);
    debug_http_register(footer);
    herdr_ui_set_info(footer);
}

void supervisor_start(void)
{
    static const link_hooks_t hooks = {
        .on_line = herdr_ui_on_line,
        .on_status = herdr_ui_set_conn,
        .on_live = http_service_mark_valid,  // a new image counts as good once it works end to end
    };
    link_init(&hooks);
    wifi_start(on_ip);  // creates the link state the validation task waits on
    xTaskCreate(valid_timer_task, "valid", 3072, NULL, 3, NULL);
    // Big stack (ECDH handshake) in PSRAM: internal RAM is needed for the camera DMA buffer.
    xTaskCreateWithCaps(supervisor_task, "ssh", 24 * 1024, NULL, 5, NULL, MALLOC_CAP_SPIRAM);
}

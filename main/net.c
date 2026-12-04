// Wi-Fi, pairing, and one long-lived SSH exec channel to the Mac.
// The channel runs bridge/herdr_device.py inline (no install on the Mac) and streams JSON
// lines; taps are written back as JSON lines.
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "esp_heap_caps.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "esp_ota_ops.h"
#include "mbedtls/base64.h"
#include "nvs.h"

#include "herdr.h"
#include "ui.h"
#include "pair.h"
#include "scan.h"

static const char *TAG = "net";

extern const char bridge_start[] asm("_binary_herdr_device_py_start");

#define LINE_MAX_LEN 16384
#define IDLE_LIMIT_MS 6000  // bridge sends a line every 1 s
#define READ_TIMEOUT_MS 250

typedef struct {
    char id[16];
    char key[8];
} tap_t;

typedef struct {
    void (*fn)(void *);
    void *arg;
    SemaphoreHandle_t done;
} fcall_t;

static void fcall_task(void *p)
{
    fcall_t *c = p;
    c->fn(c->arg);
    xSemaphoreGive(c->done);
    vTaskDelete(NULL);
}

void herdr_flash_run(void (*fn)(void *), void *arg)
{
    fcall_t c = {fn, arg, xSemaphoreCreateBinary()};
    xTaskCreate(fcall_task, "flash", 4096, &c, 5, NULL);  // internal stack
    xSemaphoreTake(c.done, portMAX_DELAY);
    vSemaphoreDelete(c.done);
}

static QueueHandle_t taps;
static EventGroupHandle_t wifi_ev;
static atomic_int unpair_req;  // 0 none, 1 forget the Mac, 2 forget the Mac and Wi-Fi  // set from the UI task, read by the ssh task
#define WIFI_UP BIT0

typedef struct {
    char ssid[33];
    char pass[65];
} wifi_creds_t;

static bool wifi_have;  // credentials configured: keep (re)connecting

static void on_wifi(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        if (wifi_have) esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        xEventGroupClearBits(wifi_ev, WIFI_UP);
        if (wifi_have) esp_wifi_connect();
    } else if (base == IP_EVENT) {
        ip_event_got_ip_t *e = data;
        char ip[16];
        snprintf(ip, sizeof(ip), IPSTR, IP2STR(&e->ip_info.ip));
        herdr_ota_start(ip);
        xEventGroupSetBits(wifi_ev, WIFI_UP);
    }
}

typedef struct {
    wifi_creds_t *w;
    bool ok;
} wload_t;

// NVS reads go through the flash API too: never from a PSRAM-stack task directly.
static void wifi_load_cb(void *arg)
{
    wload_t *l = arg;
    nvs_handle_t h;
    l->ok = false;
    if (nvs_open("herdr", NVS_READONLY, &h)) return;
    size_t n = sizeof(*l->w);
    l->ok = nvs_get_blob(h, "wifi", l->w, &n) == ESP_OK && n == sizeof(*l->w);
    nvs_close(h);
}

static bool wifi_load(wifi_creds_t *w)
{
    wload_t l = {w, false};
    herdr_flash_run(wifi_load_cb, &l);
    return l.ok;
}

static void wifi_apply(const wifi_creds_t *w)
{
    wifi_config_t wc = {0};
    strlcpy((char *)wc.sta.ssid, w->ssid, sizeof(wc.sta.ssid));
    strlcpy((char *)wc.sta.password, w->pass, sizeof(wc.sta.password));
    wifi_have = true;
    esp_wifi_disconnect();
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    esp_wifi_connect();
}

static void wifi_erase_cb(void *arg)
{
    nvs_handle_t h;
    if (nvs_open("herdr", NVS_READWRITE, &h) == ESP_OK) {
        nvs_erase_key(h, "wifi");
        nvs_commit(h);
        nvs_close(h);
    }
}

static void wifi_forget(void)
{
    wifi_have = false;
    esp_wifi_disconnect();
    herdr_flash_run(wifi_erase_cb, NULL);
}

static void wifi_save_cb(void *arg)
{
    nvs_handle_t h;
    if (nvs_open("herdr", NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "wifi", arg, sizeof(wifi_creds_t));
        nvs_commit(h);
        nvs_close(h);
    }
}

static void mark_valid_cb(void *arg)
{
    esp_ota_mark_app_valid_cancel_rollback();
}

static void wifi_start(void)
{
    wifi_ev = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_wifi, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_wifi, NULL));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
    wifi_creds_t w;
    if (wifi_load(&w)) wifi_apply(&w);
}

// Standard Wi-Fi QR: WIFI:T:WPA;S:<ssid>;P:<pass>;;  with \ ; , : " escaped by a backslash.
static bool wifi_qr_parse(const char *qr, wifi_creds_t *w)
{
    memset(w, 0, sizeof(*w));
    if (strncmp(qr, "WIFI:", 5)) return false;
    const char *p = qr + 5;
    while (*p) {
        if (*p == ';') {  // empty field, e.g. the closing ";;"
            p++;
            continue;
        }
        char key = *p;
        if (p[1] != ':') return false;
        p += 2;
        char val[72];
        size_t n = 0;
        while (*p && *p != ';') {
            if (*p == '\\' && p[1]) p++;
            if (n < sizeof(val) - 1) val[n++] = *p;
            p++;
        }
        val[n] = 0;
        if (*p == ';') p++;
        if (key == 'S') {
            if (n >= sizeof(w->ssid)) return false;
            strcpy(w->ssid, val);
        } else if (key == 'P') {
            if (n >= sizeof(w->pass)) return false;
            strcpy(w->pass, val);
        }
    }
    return w->ssid[0] != 0;
}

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
        if (xEventGroupWaitBits(wifi_ev, WIFI_UP, pdFALSE, pdTRUE, pdMS_TO_TICKS(30000)) & WIFI_UP) {
            herdr_flash_run(wifi_save_cb, &w);
            return;
        }
        wifi_forget();  // wrong password or SSID: scan again
        herdr_ui_set_conn("Wi-Fi failed");
        vTaskDelay(pdMS_TO_TICKS(3000));
    }
}

// Remote command: the bridge script, base64 on the command line, run by the Mac's python3.
static char *build_command(const pair_cfg_t *cfg)
{
    size_t src = strlen(bridge_start), n = 0;
    size_t cap = 4 * ((src + 2) / 3) + 1;
    unsigned char *b64 = malloc(cap);
    if (!b64 || mbedtls_base64_encode(b64, cap, &n, (const unsigned char *)bridge_start, src)) {
        free(b64);
        return NULL;
    }
    b64[n] = 0;
    size_t len = n + 2 * sizeof(cfg->sock) + 2 * sizeof(cfg->herdr) + 160;
    char *cmd = malloc(len);
    if (cmd) {
        int o = 0;
        if (cfg->sock[0]) o += snprintf(cmd + o, len - o, "HERDR_SOCKET_PATH='%s' HERDR_BIN='%s' ", cfg->sock, cfg->herdr);
        snprintf(cmd + o, len - o, "/usr/bin/python3 -c \"import base64;exec(base64.b64decode('%s'))\"", b64);
    }
    free(b64);
    return cmd;
}

static void run_once(const pair_cfg_t *cfg, char *line)
{
    herdr_ui_set_conn("ssh connecting");
    char err[48] = "";
    ssh_key key = NULL;
    ssh_session s = NULL;
    ssh_channel ch = NULL;
    char *cmd = NULL;
    if (ssh_pki_import_privkey_base64(cfg->key, NULL, NULL, NULL, &key) != SSH_OK) {
        herdr_ui_set_conn("bad stored key");
        vTaskDelay(pdMS_TO_TICKS(10000));
        return;
    }
    s = pair_connect(cfg, key, err, sizeof(err));
    if (!s) {
        ESP_LOGW(TAG, "connect: %s", err);
        herdr_ui_set_conn(err);
        vTaskDelay(pdMS_TO_TICKS(8000));
        goto out;
    }
    cmd = build_command(cfg);
    ch = ssh_channel_new(s);
    if (!cmd || !ch || ssh_channel_open_session(ch) != SSH_OK || ssh_channel_request_exec(ch, cmd) != SSH_OK) {
        ESP_LOGW(TAG, "channel failed: %s", ssh_get_error(s));
        goto out;
    }
    herdr_ui_set_conn("live");
    herdr_flash_run(mark_valid_cb, NULL);  // a new OTA image counts as good once it works

    size_t len = 0;
    TickType_t last_rx = xTaskGetTickCount();
    while (!unpair_req && xTaskGetTickCount() - last_rx < pdMS_TO_TICKS(IDLE_LIMIT_MS)) {
        char buf[512];
        int n = ssh_channel_read_timeout(ch, buf, sizeof(buf), 0, READ_TIMEOUT_MS);
        if (n > 0) {
            last_rx = xTaskGetTickCount();
            for (int i = 0; i < n; i++) {
                if (buf[i] == '\n') {
                    line[len] = 0;
                    if (len) herdr_ui_on_line(line);
                    len = 0;
                } else if (len < LINE_MAX_LEN - 1) {
                    line[len++] = buf[i];
                } else {
                    len = 0;  // oversized line, drop
                }
            }
        } else if ((n < 0 && n != SSH_AGAIN) || ssh_channel_is_eof(ch)) {  // SSH_AGAIN = read timeout
            ESP_LOGW(TAG, "read ended (%d)", n);
            break;
        }
        tap_t t;
        while (xQueueReceive(taps, &t, 0)) {
            char o[64];
            int m;
            if (!strcmp(t.key, "watch")) {  // open (id) or close ("") an agent's screen view
                m = t.id[0] ? snprintf(o, sizeof(o), "{\"watch\":\"%s\"}\n", t.id) : snprintf(o, sizeof(o), "{\"watch\":null}\n");
            } else {
                m = snprintf(o, sizeof(o), "{\"id\":\"%s\",\"key\":\"%s\"}\n", t.id, t.key);
            }
            if (ssh_channel_write(ch, o, m) < 0) goto out;
        }
    }
out:
    herdr_ui_set_conn("offline");
    free(cmd);
    if (ch) ssh_channel_free(ch);
    if (s) {
        ssh_disconnect(s);
        ssh_free(s);
    }
    ssh_key_free(key);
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

static void ssh_task(void *arg)
{
    char *line = malloc(LINE_MAX_LEN);
    assert(line);
    ssh_init();
    static pair_cfg_t cfg;
    for (;;) {
        wifi_creds_t w;
        if (!wifi_load(&w)) wifi_provision();
        herdr_ui_set_conn("wifi...");
        xEventGroupWaitBits(wifi_ev, WIFI_UP, pdFALSE, pdTRUE, portMAX_DELAY);
        if (!pair_load(&cfg)) pair_until_done(&cfg);
        run_once(&cfg, line);
        if (unpair_req) {
            if (unpair_req == 2) wifi_forget();
            unpair_req = 0;
            pair_clear();
            continue;
        }
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

void herdr_net_send_key(const char *id, const char *key)
{
    tap_t t;
    strlcpy(t.id, id, sizeof(t.id));
    strlcpy(t.key, key, sizeof(t.key));
    xQueueSend(taps, &t, 0);
}

void herdr_net_unpair(bool wifi_too)
{
    unpair_req = wifi_too ? 2 : 1;
}

// An image that survived 20 s counts as good (crash loops revert), whether or not the Mac is paired.
// Keep a new image only once it has a Wi-Fi link and has run 20 s. An image that boots but cannot get
// online stays "pending", so the next reset rolls back to the previous one (USB serial is not always reachable).
static void valid_timer_task(void *arg)
{
    xEventGroupWaitBits(wifi_ev, WIFI_UP, pdFALSE, pdTRUE, portMAX_DELAY);
    vTaskDelay(pdMS_TO_TICKS(20000));
    herdr_flash_run(mark_valid_cb, NULL);
    vTaskDelete(NULL);
}

void herdr_net_start(void)
{
    taps = xQueueCreate(4, sizeof(tap_t));
    wifi_start();  // creates wifi_ev, which the validation task waits on
    xTaskCreate(valid_timer_task, "valid", 3072, NULL, 3, NULL);
    // Big stack (ECDH handshake) in PSRAM: internal RAM is needed for the camera DMA buffer.
    xTaskCreateWithCaps(ssh_task, "ssh", 24 * 1024, NULL, 5, NULL, MALLOC_CAP_SPIRAM);
}

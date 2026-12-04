#include "wifi.h"

#include <stdio.h>
#include <string.h>

#include "esp_event.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "nvs.h"

#include "flash_task.h"

static EventGroupHandle_t wifi_ev;
static void (*ip_cb)(const char *ip);
#define WIFI_UP BIT0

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
        if (ip_cb) ip_cb(ip);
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

bool wifi_load(wifi_creds_t *w)
{
    wload_t l = {w, false};
    flash_run(wifi_load_cb, &l);
    return l.ok;
}

void wifi_apply(const wifi_creds_t *w)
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

void wifi_forget(void)
{
    wifi_have = false;
    esp_wifi_disconnect();
    flash_run(wifi_erase_cb, NULL);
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

void wifi_start(void (*on_ip)(const char *ip))
{
    ip_cb = on_ip;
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


void wifi_save(const wifi_creds_t *w)
{
    flash_run(wifi_save_cb, (void *)w);
}

bool wifi_wait_up(uint32_t timeout_ms)
{
    TickType_t t = timeout_ms == UINT32_MAX ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms);
    return xEventGroupWaitBits(wifi_ev, WIFI_UP, pdFALSE, pdTRUE, t) & WIFI_UP;
}

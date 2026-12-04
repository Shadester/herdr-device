// LAN HTTP service on port 8080: POST /ota pushes a new firmware image (see tools/ota.sh), and other
// modules add endpoints with http_service_add. Every request needs the device's token: header
// "X-Token: <token>" or query "?t=<token>". The token is random per device, kept in NVS and shown on the
// screen footer, so only someone looking at the device can use the service.
#include "http_service.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "flash_task.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "http";
static char token[17];
static httpd_handle_t server;
static void (*status_cb)(const char *text);

static void status(const char *text)
{
    if (status_cb) status_cb(text);
}

static void load_token(void)
{
    nvs_handle_t h;
    if (nvs_open("herdr", NVS_READWRITE, &h)) return;
    size_t n = sizeof(token);
    if (nvs_get_str(h, "otatok", token, &n) != ESP_OK) {
        snprintf(token, sizeof(token), "%08lx", (unsigned long)esp_random());
        nvs_set_str(h, "otatok", token);
        nvs_commit(h);
    }
    nvs_close(h);
}

bool http_service_auth(httpd_req_t *r)
{
    char given[24] = "", q[96] = "";
    bool ok = httpd_req_get_hdr_value_str(r, "X-Token", given, sizeof(given)) == ESP_OK;
    if (!ok && httpd_req_get_url_query_str(r, q, sizeof(q)) == ESP_OK)
        ok = httpd_query_key_value(q, "t", given, sizeof(given)) == ESP_OK;
    if (!ok || strcmp(given, token)) {
        httpd_resp_send_err(r, HTTPD_401_UNAUTHORIZED, "bad token");
        return false;
    }
    return true;
}

void http_service_add(const char *uri, httpd_method_t method, esp_err_t (*handler)(httpd_req_t *))
{
    httpd_uri_t u = {.uri = uri, .method = method, .handler = handler};
    if (server) httpd_register_uri_handler(server, &u);
}

static esp_err_t ota_post(httpd_req_t *r)
{
    if (!http_service_auth(r)) return ESP_FAIL;
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part || r->content_len == 0 || r->content_len > part->size) {
        httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "bad length");
        return ESP_FAIL;
    }
    esp_ota_handle_t h;
    if (esp_ota_begin(part, r->content_len, &h) != ESP_OK) {
        httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "ota begin");
        return ESP_FAIL;
    }
    status("updating firmware");
    char *buf = malloc(4096);
    size_t left = r->content_len;
    bool ok = buf != NULL;
    while (ok && left) {
        int n = httpd_req_recv(r, buf, left < 4096 ? left : 4096);
        if (n == HTTPD_SOCK_ERR_TIMEOUT) continue;
        if (n <= 0 || esp_ota_write(h, buf, n) != ESP_OK) ok = false;
        else left -= n;
    }
    free(buf);
    if (!ok || esp_ota_end(h) != ESP_OK || esp_ota_set_boot_partition(part) != ESP_OK) {
        if (!ok) esp_ota_abort(h);
        ESP_LOGE(TAG, "update failed");
        status("update failed");
        httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "update failed");
        return ESP_FAIL;
    }
    httpd_resp_sendstr(r, "ok, rebooting\n");
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
    return ESP_OK;
}


const char *http_service_start(void (*on_status)(const char *text))
{
    status_cb = on_status;
    load_token();
    if (server) return token;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 8080;
    cfg.stack_size = 12288;  // /screen renders the LVGL snapshot in this task: 8 KB left 1 KB free
    cfg.recv_wait_timeout = 15;
    if (httpd_start(&server, &cfg) != ESP_OK) return token;
    http_service_add("/ota", HTTP_POST, ota_post);
    return token;
}

static void mark_valid_cb(void *arg)
{
    esp_ota_mark_app_valid_cancel_rollback();
}

void http_service_mark_valid(void)
{
    flash_run(mark_valid_cb, NULL);
}

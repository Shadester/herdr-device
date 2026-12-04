// LAN firmware push: POST /ota (port 8080) with header "X-Token: <token>" and the app .bin
// as the body. The token is random per device, kept in NVS and shown on the screen footer,
// so only someone looking at the device can update it. See tools/ota.sh.
#include <stdio.h>
#include <string.h>

#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_random.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "herdr.h"
#include "ui.h"
#include "scan.h"

static const char *TAG = "ota";
static char token[17];
static char info_text[64];  // footer text (IP + token), restored after a demo screenshot
static httpd_handle_t server;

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

static esp_err_t ota_post(httpd_req_t *r)
{
    char hdr[24] = "";
    if (httpd_req_get_hdr_value_str(r, "X-Token", hdr, sizeof(hdr)) != ESP_OK || strcmp(hdr, token)) {
        httpd_resp_send_err(r, HTTPD_401_UNAUTHORIZED, "bad token");
        return ESP_FAIL;
    }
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
    herdr_ui_set_conn("updating firmware");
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
        herdr_ui_set_conn("update failed");
        httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "update failed");
        return ESP_FAIL;
    }
    httpd_resp_sendstr(r, "ok, rebooting\n");
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
    return ESP_OK;
}

// GET /frame?t=<token>: last camera frame as PGM, for tuning the QR decoder offline.
static esp_err_t frame_get(httpd_req_t *r)
{
    char q[48] = "";
    char t[24] = "";
    httpd_req_get_url_query_str(r, q, sizeof(q));
    if (httpd_query_key_value(q, "t", t, sizeof(t)) != ESP_OK || strcmp(t, token)) {
        httpd_resp_send_err(r, HTTPD_401_UNAUTHORIZED, "bad token");
        return ESP_FAIL;
    }
    int w, h;
    const uint8_t *f = scan_debug_frame(&w, &h);
    if (!f) {
        httpd_resp_send_err(r, HTTPD_404_NOT_FOUND, "no frame");
        return ESP_FAIL;
    }
    char hdr[24];
    int n = snprintf(hdr, sizeof(hdr), "P5 %d %d 255\n", w, h);
    httpd_resp_set_type(r, "image/x-portable-graymap");
    httpd_resp_send_chunk(r, hdr, n);
    for (int off = 0; off < w * h; off += 16384) httpd_resp_send_chunk(r, (const char *)f + off, 16384 < w * h - off ? 16384 : w * h - off);
    return httpd_resp_send_chunk(r, NULL, 0);
}

// POST /pair (X-Token): body is the heeler.pair code text; stands in for scanning its dense QR.
static esp_err_t pair_post(httpd_req_t *r)
{
    char hdr[24] = "", code[1024];
    if (httpd_req_get_hdr_value_str(r, "X-Token", hdr, sizeof(hdr)) != ESP_OK || strcmp(hdr, token)) {
        httpd_resp_send_err(r, HTTPD_401_UNAUTHORIZED, "bad token");
        return ESP_FAIL;
    }
    int n = r->content_len < (int)sizeof(code) - 1 ? r->content_len : (int)sizeof(code) - 1;
    for (int got = 0; got < n;) {
        int k = httpd_req_recv(r, code + got, n - got);
        if (k <= 0) return ESP_FAIL;
        got += k;
    }
    code[n] = 0;
    while (n && (code[n - 1] == '\n' || code[n - 1] == '\r' || code[n - 1] == ' ')) code[--n] = 0;
    if (!scan_inject(code)) {
        httpd_resp_send_err(r, HTTPD_400_BAD_REQUEST, "not a pairing code, or device not waiting for one");
        return ESP_FAIL;
    }
    return httpd_resp_sendstr(r, "ok\n");
}

// GET /beep?t=<token>: play the chime (speaker check).
static esp_err_t beep_get(httpd_req_t *r)
{
    char q[48] = "", t[24] = "";
    httpd_req_get_url_query_str(r, q, sizeof(q));
    if (httpd_query_key_value(q, "t", t, sizeof(t)) != ESP_OK || strcmp(t, token)) {
        httpd_resp_send_err(r, HTTPD_401_UNAUTHORIZED, "bad token");
        return ESP_FAIL;
    }
    beep_done();
    vTaskDelay(pdMS_TO_TICKS(1200));
    return httpd_resp_sendstr(r, beep_status());
}

// GET /stats?t=<token>: heap, PSRAM and per-task stack headroom, as plain text (memory review).
static esp_err_t stats_get(httpd_req_t *r)
{
    char q[48] = "", t[24] = "";
    httpd_req_get_url_query_str(r, q, sizeof(q));
    if (httpd_query_key_value(q, "t", t, sizeof(t)) != ESP_OK || strcmp(t, token)) {
        httpd_resp_send_err(r, HTTPD_401_UNAUTHORIZED, "bad token");
        return ESP_FAIL;
    }
    UBaseType_t n = uxTaskGetNumberOfTasks();
    TaskStatus_t *ts = malloc(n * sizeof(TaskStatus_t));
    char *o = malloc(3072);
    if (!ts || !o) {
        free(ts);
        free(o);
        httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "no memory");
        return ESP_FAIL;
    }
    n = uxTaskGetSystemState(ts, n, NULL);
    int len = 0;
    wifi_ap_record_t ap;
    int rssi = esp_wifi_sta_get_ap_info(&ap) == ESP_OK ? ap.rssi : 0;
    len += snprintf(o + len, 3072 - len, "uptime_s %lld  reset_reason %d  rssi %d\n", esp_timer_get_time() / 1000000, (int)esp_reset_reason(), rssi);
    static const struct { const char *name; uint32_t caps; } regions[] = {
        {"internal", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT}, {"dma", MALLOC_CAP_DMA}, {"psram", MALLOC_CAP_SPIRAM}};
    for (int i = 0; i < 3; i++)
        len += snprintf(o + len, 3072 - len, "%-8s total %7u free %7u min_free %7u largest %7u\n", regions[i].name,
                        (unsigned)heap_caps_get_total_size(regions[i].caps), (unsigned)heap_caps_get_free_size(regions[i].caps),
                        (unsigned)heap_caps_get_minimum_free_size(regions[i].caps),
                        (unsigned)heap_caps_get_largest_free_block(regions[i].caps));
    len += snprintf(o + len, 3072 - len, "tasks %u (name prio stack_free_bytes)\n", (unsigned)n);
    for (UBaseType_t i = 0; i < n && len < 3072 - 80; i++)
        len += snprintf(o + len, 3072 - len, "  %-16s %2u %6u\n", ts[i].pcTaskName, (unsigned)ts[i].uxCurrentPriority,
                        (unsigned)ts[i].usStackHighWaterMark);
    httpd_resp_set_type(r, "text/plain");
    esp_err_t e = httpd_resp_send(r, o, len);
    free(ts);
    free(o);
    return e;
}

// Canned bridge line for README screenshots (/screen?demo=1): made-up tab names, one of each state.
static const char DEMO_FMT[] =
    "{\"agents\":["
    "{\"id\":\"w1:p1\",\"title\":\"private-ios\",\"status\":\"blocked\",\"ctx\":182000,\"ctx_pct\":18},"
    "{\"id\":\"w1:p2\",\"title\":\"private-api\",\"status\":\"working\",\"ctx\":310000,\"ctx_pct\":31},"
    "{\"id\":\"w1:p4\",\"title\":\"private-docs\",\"status\":\"done\",\"ctx\":61000,\"ctx_pct\":6},"
    "{\"id\":\"w1:p6\",\"title\":\"private-web\",\"status\":\"idle\",\"ctx\":107000,\"ctx_pct\":11}],"
    "\"view\":null,\"usage\":{\"h5\":42,\"d7\":31,\"h5_reset\":\"18:39\",\"d7_reset\":\"Tue 10:00\"},\"asleep\":false,\"dark\":%s}";

// GET /screen?t=<token>[&demo=1]: the LCD as PPM.
static esp_err_t screen_get(httpd_req_t *r)
{
    char q[80] = "", t[24] = "";
    httpd_req_get_url_query_str(r, q, sizeof(q));
    if (httpd_query_key_value(q, "t", t, sizeof(t)) != ESP_OK || strcmp(t, token)) {
        httpd_resp_send_err(r, HTTPD_401_UNAUTHORIZED, "bad token");
        return ESP_FAIL;
    }
    char demo[4] = "";
    if (httpd_query_key_value(q, "demo", demo, sizeof(demo)) == ESP_OK && demo[0] == '1') {
        herdr_ui_set_info("192.168.1.x  ota:xxxxxxxx");  // no real IP or token in a public image
        char theme[8] = "", line[640];  // &theme=light or dark; default dark
        httpd_query_key_value(q, "theme", theme, sizeof(theme));
        snprintf(line, sizeof(line), DEMO_FMT, strcmp(theme, "light") ? "true" : "false");
        herdr_ui_on_line(line);  // the next real bridge line (within 1 s) puts the real data and theme back
        vTaskDelay(pdMS_TO_TICKS(150));
    }
    int w, h;
    uint16_t *b = herdr_ui_screenshot(&w, &h);
    if (demo[0] == '1') herdr_ui_set_info(info_text);
    if (!b) {
        httpd_resp_send_err(r, HTTPD_500_INTERNAL_SERVER_ERROR, "snapshot failed");
        return ESP_FAIL;
    }
    char hdr[24];
    httpd_resp_set_type(r, "image/x-portable-pixmap");
    httpd_resp_send_chunk(r, hdr, snprintf(hdr, sizeof(hdr), "P6 %d %d 255\n", w, h));
    uint8_t row[480 * 3];
    for (int y = 0; y < h; y++) {
        const uint16_t *src = b + y * w;
        for (int x = 0; x < w; x++) {
            uint16_t c = src[x];
            row[x * 3] = ((c >> 8) & 0xF8) | (c >> 13);
            row[x * 3 + 1] = ((c >> 3) & 0xFC) | ((c >> 9) & 3);
            row[x * 3 + 2] = ((c << 3) & 0xF8) | ((c >> 2) & 7);
        }
        httpd_resp_send_chunk(r, (const char *)row, w * 3);
    }
    heap_caps_free(b);
    return httpd_resp_send_chunk(r, NULL, 0);
}

void herdr_ota_start(const char *ip)
{
    load_token();
    snprintf(info_text, sizeof(info_text), "%s  ota:%s", ip, token);
    herdr_ui_set_info(info_text);
    if (server) return;
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = 8080;
    cfg.stack_size = 12288;  // /screen renders the LVGL snapshot in this task: 8 KB left 1 KB free
    cfg.recv_wait_timeout = 15;
    if (httpd_start(&server, &cfg) != ESP_OK) return;
    httpd_uri_t uri = {.uri = "/ota", .method = HTTP_POST, .handler = ota_post};
    httpd_register_uri_handler(server, &uri);
    httpd_uri_t fr = {.uri = "/frame", .method = HTTP_GET, .handler = frame_get};
    httpd_register_uri_handler(server, &fr);
    httpd_uri_t pr = {.uri = "/pair", .method = HTTP_POST, .handler = pair_post};
    httpd_register_uri_handler(server, &pr);
    httpd_uri_t bp = {.uri = "/beep", .method = HTTP_GET, .handler = beep_get};
    httpd_register_uri_handler(server, &bp);
    httpd_uri_t st = {.uri = "/stats", .method = HTTP_GET, .handler = stats_get};
    httpd_register_uri_handler(server, &st);
    httpd_uri_t sc = {.uri = "/screen", .method = HTTP_GET, .handler = screen_get};
    httpd_register_uri_handler(server, &sc);
}

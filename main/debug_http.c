// Debug and maintenance endpoints (all need the device token, see http_service.h). They sit in the app
// because each one reaches into a different module:
//   GET /screen[?demo=1[&view=1]&theme=light|dark]  the LCD as PPM (demo = canned data, masked footer)
//   GET /frame   last camera frame (PGM)   POST /pair  a pairing code, instead of scanning its QR
//   GET /beep    play the chime            GET /stats  heap, PSRAM and task stack headroom
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "app.h"
#include "audio.h"
#include "board.h"
#include "camera_scan.h"
#include "http_service.h"
#include "ui.h"

static char footer[64];  // real footer (IP + token), restored after a demo screenshot

// GET /frame?t=<token>: last camera frame as PGM, for tuning the QR decoder offline.
static esp_err_t frame_get(httpd_req_t *r)
{
    if (!http_service_auth(r)) return ESP_FAIL;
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
    if (!http_service_auth(r)) return ESP_FAIL;
    char code[1024];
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

// GET /beep?t=<token>[&kind=wait]: play the chime, or the "waiting" alert (speaker check).
static esp_err_t beep_get(httpd_req_t *r)
{
    if (!http_service_auth(r)) return ESP_FAIL;
    char q[48] = "", kind[8] = "";
    httpd_req_get_url_query_str(r, q, sizeof(q));
    if (httpd_query_key_value(q, "kind", kind, sizeof(kind)) == ESP_OK && !strcmp(kind, "wait")) audio_alert();
    else audio_chime();
    vTaskDelay(pdMS_TO_TICKS(1200));
    return httpd_resp_sendstr(r, audio_status());
}

// GET /stats?t=<token>: heap, PSRAM and per-task stack headroom, as plain text (memory review).
static esp_err_t stats_get(httpd_req_t *r)
{
    if (!http_service_auth(r)) return ESP_FAIL;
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
    int16_t acc[3];  // raw, 16384 per g: hold the device in each orientation to check the rotation table
    if (board_accel(acc)) len += snprintf(o + len, 3072 - len, "accel %d %d %d\n", acc[0], acc[1], acc[2]);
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
    "{\"multi\":%s,\"agents\":["
    "{\"id\":\"w1:p1\",\"title\":\"private-ios\",\"status\":\"blocked\",\"ctx\":182000,\"ctx_pct\":18,\"mach\":\"Local\"},"
    "{\"id\":\"w1:p2\",\"title\":\"private-api\",\"status\":\"working\",\"ctx\":310000,\"ctx_pct\":31,\"mach\":\"Local\"},"
    "{\"id\":\"r1:w1:p4\",\"title\":\"private-docs\",\"status\":\"done\",\"mach\":\"build-mac\"},"
    "{\"id\":\"r1:w1:p6\",\"title\":\"private-web\",\"status\":\"idle\",\"mach\":\"build-mac\"}],"
    "\"view\":%s,\"usage\":{\"h5\":42,\"d7\":31,\"h5_reset\":\"18:39\",\"d7_reset\":\"Tue 10:00\"},\"asleep\":false,\"dark\":%s}";

// One agent's screen for the demo: made-up session, colour runs as the bridge sends them.
static const char DEMO_VIEW[] =
    "{\"id\":\"w1:p2\",\"title\":\"private-api\",\"status\":\"working\",\"q\":\"\",\"opts\":[],\"runs\":["
    "[[\"  \",\"3fb950\"],[\"Update(src/session.ts)\",\"\"]],"
    "[[\"      Added 6 lines, removed 2 lines\",\"8b949e\"]],"
    "[[\"  \",\"3fb950\"],[\"Bash(npm test -- session)\",\"\"]],"
    "[[\"      \",\"8b949e\"],[\"PASS\",\"3fb950\"],[\" src/session.test.ts (14 tests)\",\"8b949e\"]],"
    "[[\"  Refresh tokens now rotate on every use\",\"\"]],"
    "[[\"  and the old token stops working at once.\",\"\"]],"
    "[[\"  Whisking...  \",\"d29922\"],[\"(12s   1.8k tokens)\",\"8b949e\"]]"
    "]}";

// GET /screen?t=<token>[&rot=0..3][&demo=1[&view=1][&theme=light|dark]]: the LCD as PPM. view=1 opens an agent's screen;
// vol=1 shows the volume screen in the capture (and closes it again); rot turns the screen for hold seconds (default 30; 0 landscape, 1 portrait, 2 landscape turned over, 3 portrait turned over).
static esp_err_t screen_get(httpd_req_t *r)
{
    if (!http_service_auth(r)) return ESP_FAIL;
    char q[96] = "";
    httpd_req_get_url_query_str(r, q, sizeof(q));
    char demo[4] = "", rot[4] = "", hold[8] = "";
    if (httpd_query_key_value(q, "rot", rot, sizeof(rot)) == ESP_OK && rot[0] >= '0' && rot[0] <= '3') {
        int secs = httpd_query_key_value(q, "hold", hold, sizeof(hold)) == ESP_OK ? atoi(hold) : 30;
        herdr_ui_demo_rotate(rot[0] - '0', secs > 0 && secs <= 3600 ? secs : 30);
    }
    if (httpd_query_key_value(q, "demo", demo, sizeof(demo)) == ESP_OK && demo[0] == '1') {
        herdr_ui_set_info("192.168.1.x  ota:xxxxxxxx");  // no real IP or token in a public image
        char theme[8] = "", view[4] = "", multi[4] = "", line[1536];  // &theme=light or dark (default dark); &view=1 opens an agent
        httpd_query_key_value(q, "theme", theme, sizeof(theme));
        bool detail = httpd_query_key_value(q, "view", view, sizeof(view)) == ESP_OK && view[0] == '1';
        if (detail) herdr_ui_demo_watch("w1:p2");
        bool many = httpd_query_key_value(q, "multi", multi, sizeof(multi)) == ESP_OK && multi[0] == '1';  // rows say where they run
        snprintf(line, sizeof(line), DEMO_FMT, many ? "true" : "false", detail ? DEMO_VIEW : "null", strcmp(theme, "light") ? "true" : "false");
        herdr_ui_on_line(line);  // the next real bridge line (within 1 s) puts the real data and theme back
        vTaskDelay(pdMS_TO_TICKS(150));
    }
    char vol[4] = "";
    bool volume = httpd_query_key_value(q, "vol", vol, sizeof(vol)) == ESP_OK && vol[0] == '1';
    if (volume) {
        herdr_ui_demo_volume(true);
        vTaskDelay(pdMS_TO_TICKS(150));
    }
    int w, h;
    uint16_t *b = herdr_ui_screenshot(&w, &h);
    if (volume) herdr_ui_demo_volume(false);
    if (demo[0] == '1') herdr_ui_set_info(footer);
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


void debug_http_register(const char *footer_text)
{
    static bool done;
    snprintf(footer, sizeof(footer), "%s", footer_text);
    if (done) return;
    done = true;
    http_service_add("/frame", HTTP_GET, frame_get);
    http_service_add("/pair", HTTP_POST, pair_post);
    http_service_add("/beep", HTTP_GET, beep_get);
    http_service_add("/stats", HTTP_GET, stats_get);
    http_service_add("/screen", HTTP_GET, screen_get);
}

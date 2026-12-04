// One SSH exec channel to the Mac, running the bridge script (bridge/herdr_device.py) inline: nothing is
// installed on the Mac. The bridge streams JSON lines; taps are written back as JSON lines.
#include "bridge_link.h"

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "mbedtls/base64.h"

#include "flash_task.h"

static const char *TAG = "link";

extern const char bridge_start[] asm("_binary_herdr_device_py_start");

#define IDLE_LIMIT_MS 15000  // bridge sends a line every 1 s; a slow herdr call can hold one back for up to ~12 s
#define READ_TIMEOUT_MS 250

typedef struct {
    char id[16];
    char key[8];
} tap_t;

static QueueHandle_t taps;
static link_hooks_t hooks;

static void status(const char *text)
{
    if (hooks.on_status) hooks.on_status(text);
}

void link_init(const link_hooks_t *h)
{
    hooks = *h;
    taps = xQueueCreate(4, sizeof(tap_t));
}

void link_send_key(const char *id, const char *key)
{
    tap_t t;
    strlcpy(t.id, id, sizeof(t.id));
    strlcpy(t.key, key, sizeof(t.key));
    xQueueSend(taps, &t, 0);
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

void link_run(const pair_cfg_t *cfg, char *line, bool (*stop)(void))
{
    status("ssh connecting");
    char err[48] = "";
    ssh_key key = NULL;
    ssh_session s = NULL;
    ssh_channel ch = NULL;
    char *cmd = NULL;
    if (ssh_pki_import_privkey_base64(cfg->key, NULL, NULL, NULL, &key) != SSH_OK) {
        status("bad stored key");
        vTaskDelay(pdMS_TO_TICKS(10000));
        return;
    }
    s = pair_connect(cfg, key, err, sizeof(err));
    if (!s) {
        ESP_LOGW(TAG, "connect: %s", err);
        status(err);
        vTaskDelay(pdMS_TO_TICKS(3000));
        goto out;
    }
    cmd = build_command(cfg);
    ch = ssh_channel_new(s);
    if (!cmd || !ch || ssh_channel_open_session(ch) != SSH_OK || ssh_channel_request_exec(ch, cmd) != SSH_OK) {
        ESP_LOGW(TAG, "channel failed: %s", ssh_get_error(s));
        goto out;
    }
    status("live");
    if (hooks.on_live) hooks.on_live();

    size_t len = 0;
    TickType_t last_rx = xTaskGetTickCount();
    while (!(stop && stop()) && xTaskGetTickCount() - last_rx < pdMS_TO_TICKS(IDLE_LIMIT_MS)) {
        char buf[512];
        int n = ssh_channel_read_timeout(ch, buf, sizeof(buf), 0, READ_TIMEOUT_MS);
        if (n > 0) {
            last_rx = xTaskGetTickCount();
            for (int i = 0; i < n; i++) {
                if (buf[i] == '\n') {
                    line[len] = 0;
                    if (len) hooks.on_line(line);
                    len = 0;
                } else if (len < LINK_LINE_MAX - 1) {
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
    status("offline");
    free(cmd);
    if (ch) ssh_channel_free(ch);
    if (s) {
        ssh_disconnect(s);
        ssh_free(s);
    }
    ssh_key_free(key);
}


// Camera QR scanner for the Heeler pairing code. OV5640 grayscale -> quirc.
#include "scan.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_camera.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include <math.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "quirc.h"

#include "herdr.h"
#include "ui.h"

static const char *TAG = "scan";

#define AXP2101_ADDR 0x34
// XGA (4:3, 2x2-binned on the sensor): SXGA reads the whole 5 MP array and scales it down, which
// takes ~0.5 s per frame; XGA halves the readout (about twice the frame rate, less noise) and
// matches the 160x120 preview exactly. The herdr pairing QR is dense (~90 modules), so fill the frame.
#define W 1024
#define H 768
// quirc runs on a 2x2-averaged image: less blur/noise sensitivity and 4x faster
#define QW (W / 2)
#define QH (H / 2)

static i2c_master_bus_handle_t bus;

// The decoder works on a private copy of the newest frame while the camera loop keeps the preview
// running at sensor speed. The copy doubles as the frame served at /frame (offline tuning).
typedef struct {
    bool grid;          // a QR finder triple was seen
    bool edge;          // ... and it touches the frame border
    int ppm10;          // module size in sensor pixels x10
    int x[4], y[4];     // its corners, sensor pixels
    TickType_t at;
} seen_t;

static struct {
    uint8_t *work;
    struct quirc *q, *qf;
    struct quirc_data *data;
    char *out;
    size_t cap;
    SemaphoreHandle_t go, done;
    TaskHandle_t task;
    atomic_bool busy, found, quit;  // shared between the scan loop and the decoder task
    seen_t seen;
    unsigned frame;
} D;

const uint8_t *scan_debug_frame(int *w, int *h)
{
    *w = W;
    *h = H;
    return D.work;
}

void scan_init(i2c_master_bus_handle_t b)
{
    bus = b;
}

// AXP2101 registers (datasheet): 0x90 LDO on/off (bit4 BLDO1, bit5 BLDO2), 0x96/0x97 BLDO1/2
// voltage (0.5 V + 0.1 V * n), 0x15 VBUS voltage limit, 0x16 VBUS current limit.
static esp_err_t axp_update(i2c_master_dev_handle_t d, uint8_t reg, uint8_t mask, uint8_t val)
{
    uint8_t v;
    esp_err_t e = i2c_master_transmit_receive(d, &reg, 1, &v, 1, 100);
    if (e != ESP_OK) return e;
    uint8_t out[2] = {reg, (uint8_t)((v & ~mask) | (val & mask))};
    return i2c_master_transmit(d, out, 2, 100);
}

static esp_err_t camera_power(bool on)
{
    i2c_master_dev_handle_t d;
    i2c_device_config_t cfg = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = AXP2101_ADDR, .scl_speed_hz = 100000};
    esp_err_t e = i2c_master_bus_add_device(bus, &cfg, &d);
    if (e != ESP_OK) return e;
    if (on) {
        e = axp_update(d, 0x15, 0x0f, 6);                    // VBUS min 4.36 V
        if (e == ESP_OK) e = axp_update(d, 0x16, 0x07, 4);   // 1500 mA
        if (e == ESP_OK) e = axp_update(d, 0x96, 0x1f, 10);  // BLDO1 1.5 V
        if (e == ESP_OK) e = axp_update(d, 0x97, 0x1f, 23);  // BLDO2 2.8 V
        if (e == ESP_OK) e = axp_update(d, 0x90, 0x30, 0x30);
    } else {
        e = axp_update(d, 0x90, 0x30, 0);
    }
    i2c_master_bus_rm_device(d);
    return e;
}

// Waveshare's examples switch ALDO1-4 on at 3.3 V (audio codec / amplifier rails, and more). Returns the
// on/off register before the change, or -1 on I2C failure.
int scan_audio_power(void)
{
    i2c_master_dev_handle_t d;
    i2c_device_config_t cfg = {.dev_addr_length = I2C_ADDR_BIT_LEN_7, .device_address = AXP2101_ADDR, .scl_speed_hz = 100000};
    if (i2c_master_bus_add_device(bus, &cfg, &d) != ESP_OK) return -1;
    uint8_t reg = 0x90, before = 0xff;
    i2c_master_transmit_receive(d, &reg, 1, &before, 1, 100);
    esp_err_t e = ESP_OK;
    for (uint8_t r = 0x92; r <= 0x95 && e == ESP_OK; r++) e = axp_update(d, r, 0x1f, 28);  // ALDO1-4: 3.3 V
    if (e == ESP_OK) e = axp_update(d, 0x90, 0x0f, 0x0f);
    i2c_master_bus_rm_device(d);
    return e == ESP_OK ? before : -1;
}

static camera_config_t cam_cfg(void)
{
    camera_config_t c = {
        .pin_pwdn = -1, .pin_reset = -1, .pin_xclk = 38,
        .pin_sccb_sda = -1, .pin_sccb_scl = -1,  // reuse the shared I2C bus
        .sccb_i2c_port = I2C_NUM_0,
        .pin_d0 = 45, .pin_d1 = 47, .pin_d2 = 48, .pin_d3 = 46,
        .pin_d4 = 42, .pin_d5 = 40, .pin_d6 = 39, .pin_d7 = 21,
        .pin_vsync = 17, .pin_href = 18, .pin_pclk = 41,
        .xclk_freq_hz = 20000000,
        .ledc_timer = LEDC_TIMER_1, .ledc_channel = LEDC_CHANNEL_1,  // backlight uses timer/channel 0
        .pixel_format = PIXFORMAT_GRAYSCALE,
        .frame_size = FRAMESIZE_XGA,
        .jpeg_quality = 12,
        .fb_count = 2,
        .fb_location = CAMERA_FB_IN_PSRAM,
        .grab_mode = CAMERA_GRAB_LATEST,
    };
    return c;
}

// Geometry of the best grid in this image, scaled to sensor pixels.
static void note_geometry(struct quirc *q, int scale)
{
    seen_t best = {0};
    for (int i = 0; i < quirc_count(q); i++) {
        struct quirc_code code;
        quirc_extract(q, i, &code);
        seen_t s = {.grid = true, .at = xTaskGetTickCount()};
        float edges = 0;
        for (int k = 0; k < 4; k++) {
            s.x[k] = code.corners[k].x * scale;
            s.y[k] = code.corners[k].y * scale;
            int k2 = (k + 1) % 4;
            float dx = (code.corners[k2].x - code.corners[k].x) * scale, dy = (code.corners[k2].y - code.corners[k].y) * scale;
            edges += sqrtf(dx * dx + dy * dy);
            if (s.x[k] < 6 || s.y[k] < 6 || s.x[k] > W - 6 || s.y[k] > H - 6) s.edge = true;
        }
        s.ppm10 = code.size ? (int)(edges / 4 * 10 / code.size) : 0;
        if (!best.grid || s.ppm10 > best.ppm10) best = s;
    }
    D.seen = best;
}

// Returns payload length if a HERDR-PAIR or WIFI: code is in the buffer, else 0.
static int decode(struct quirc *q, int scale)
{
    static unsigned n;
    quirc_end(q);
    note_geometry(q, scale);
    if (quirc_count(q) && n++ % 5 == 0) ESP_LOGI(TAG, "found %d QR grid(s), %d.%d px/module", quirc_count(q), D.seen.ppm10 / 10, D.seen.ppm10 % 10);
    for (int i = 0; i < quirc_count(q); i++) {
        struct quirc_code code;
        quirc_extract(q, i, &code);
        // The sensor may be mirrored relative to the world: retry flipped.
        quirc_decode_error_t err = quirc_decode(&code, D.data);
        if (err) {
            quirc_flip(&code);
            quirc_decode_error_t err2 = quirc_decode(&code, D.data);
            if (n % 5 == 1) ESP_LOGI(TAG, "decode failed: %s / flipped: %s", quirc_strerror(err), quirc_strerror(err2));
            err = err2;
        }
        if (err == QUIRC_SUCCESS && D.data->payload_len > 5 && (size_t)D.data->payload_len < D.cap &&
            (!memcmp(D.data->payload, "HERDR-PAIR:", 11) || !memcmp(D.data->payload, "WIFI:", 5))) {
            memcpy(D.out, D.data->payload, D.data->payload_len);
            D.out[D.data->payload_len] = 0;
            return D.data->payload_len;
        }
    }
    return 0;
}

// One frame: binned pass always; full-resolution pass only when a QR was seen but not read.
static void process_frame(void)
{
    const uint8_t *f = D.work;
    unsigned hist[256] = {0};  // white level (97th percentile) from a 1/4 sample
    for (int y = 0; y < H; y += 2)
        for (int x = 0; x < W; x += 2) hist[f[y * W + x]]++;
    unsigned acc = 0, white = 255;
    for (int v = 255; v > 0; v--) {
        acc += hist[v];
        if (acc >= (W / 2) * (H / 2) * 3 / 100) { white = v; break; }
    }
    // quirc's adaptive threshold fails on a bright-screen QR (every global cut from 130 to 200
    // decodes on a captured frame), so binarize at a fraction of the white level, rotating the
    // fraction; every 4th pair of frames is polarity-inverted (light-on-dark terminal QRs).
    static const uint8_t frac[] = {62, 78, 50, 70};
    unsigned fr = D.frame++;
    unsigned thr = white * frac[(fr >> 1) % 4] / 100;
    const uint8_t inv = (fr % 8) >= 6 ? 255 : 0;

    int w, h;
    uint8_t *buf = quirc_begin(D.q, &w, &h);
    for (int y = 0; y < QH; y++) {
        const uint8_t *r0 = f + (2 * y) * W, *r1 = r0 + W;
        for (int x = 0; x < QW; x++) {
            uint8_t v = (r0[2 * x] + r0[2 * x + 1] + r1[2 * x] + r1[2 * x + 1]) >> 2;
            buf[y * QW + x] = ((v > thr) ? 255 : 0) ^ inv;
        }
    }
    bool found = decode(D.q, 2) > 0;
    bool grid = D.seen.grid;
    if (!found && grid) {  // ~0.8 s in quirc: only worth it with a QR in view
        buf = quirc_begin(D.qf, &w, &h);
        for (int i = 0; i < W * H; i++) buf[i] = ((f[i] > thr) ? 255 : 0) ^ inv;
        found = decode(D.qf, 1) > 0;
        if (found) ESP_LOGI(TAG, "decoded at full resolution");
    } else if (found) {
        ESP_LOGI(TAG, "decoded binned");
    }
    D.found = found;
}

static void decoder_task(void *arg)
{
    for (;;) {
        xSemaphoreTake(D.go, portMAX_DELAY);
        if (D.quit) break;
        process_frame();
        D.busy = false;
    }
    xSemaphoreGive(D.done);
    vTaskSuspend(NULL);  // scan_code deletes this task
}

// ---- preview overlays (drawn into the 160x120 gray preview) ----

static void pv_dot(uint8_t *p, int x, int y)
{
    if (x >= 0 && x < 160 && y >= 0 && y < 120) p[y * 160 + x] = 255;
}

static void pv_line(uint8_t *p, int x0, int y0, int x1, int y1)
{
    int dx = abs(x1 - x0), dy = -abs(y1 - y0), sx = x0 < x1 ? 1 : -1, sy = y0 < y1 ? 1 : -1, err = dx + dy;
    for (;;) {
        pv_dot(p, x0, y0);
        pv_dot(p, x0 + 1, y0);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

// Aim guide: a dashed square. Fixed focus: too close blurs the dense herdr QR, so it decoded
// with the code well inside this box (measured on the unit), not filling it.
#define GUIDE 44
static void pv_guide(uint8_t *p)
{
    int x0 = (160 - GUIDE) / 2, y0 = (120 - GUIDE) / 2;
    for (int i = 0; i <= GUIDE; i++) {
        if ((i / 4) % 2) continue;
        pv_dot(p, x0 + i, y0);
        pv_dot(p, x0 + i, y0 + GUIDE);
        pv_dot(p, x0, y0 + i);
        pv_dot(p, x0 + GUIDE, y0 + i);
    }
}

static const char *aim_hint(char *buf, size_t n)
{
    seen_t s = D.seen;
    if (!s.grid || xTaskGetTickCount() - s.at > pdMS_TO_TICKS(1500)) return "No QR seen: put the QR inside the dashed box";
    int ppm = s.ppm10;
    if (s.edge) snprintf(buf, n, "QR touches the edge: move back a little");
    else if (ppm < 30) snprintf(buf, n, "QR seen, %d.%d px/module: move closer", ppm / 10, ppm % 10);
    else snprintf(buf, n, "QR seen (%d.%d): too close blurs it, move back slowly", ppm / 10, ppm % 10);
    return buf;
}

// Hand the scanner a pairing code that arrived over the LAN (tools/pair.sh): same result as a QR read.
bool scan_inject(const char *code)
{
    size_t n = strlen(code);
    if (!D.out || D.found || n < 12 || n >= D.cap || memcmp(code, "HERDR-PAIR:", 11)) return false;
    memcpy(D.out, code, n + 1);
    D.found = true;
    return true;
}

bool scan_code(char *out, size_t cap)
{
    bool ok = false;
    memset(&D, 0, sizeof(D));
    D.work = heap_caps_malloc(W * H, MALLOC_CAP_SPIRAM);  // 768 KB, only while scanning (freed at out:)
    D.q = quirc_new();
    D.qf = quirc_new();
    D.data = heap_caps_malloc(sizeof(*D.data), MALLOC_CAP_SPIRAM);
    D.out = out;
    D.cap = cap;
    D.go = xSemaphoreCreateBinary();
    D.done = xSemaphoreCreateBinary();
    uint8_t *preview = malloc(160 * 120);
    if (!D.work || !D.q || !D.qf || !D.data || !D.go || !D.done || !preview || quirc_resize(D.q, QW, QH) < 0 ||
        quirc_resize(D.qf, W, H) < 0)
        goto out;
    if (camera_power(true) != ESP_OK) {
        ESP_LOGE(TAG, "camera power failed");
        goto out;
    }
    vTaskDelay(pdMS_TO_TICKS(50));
    camera_config_t cfg = cam_cfg();
    esp_err_t e = esp_camera_init(&cfg);
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "camera init: %s", esp_err_to_name(e));
        camera_power(false);
        goto out;
    }
    // The OV5640 here is mounted mirrored: fix it in the sensor so preview and QR read correctly.
    // (This module has no focus motor: autofocus firmware load fails, so it is not used.)
    sensor_t *sensor = esp_camera_sensor_get();
    if (sensor) {
        sensor->set_hmirror(sensor, 1);
        // A bright screen in a dark room makes auto-exposure go long, and handheld motion then blurs
        // the dense code. Bias exposure down (shorter shutter), the white modules still saturate.
        sensor->set_ae_level(sensor, -2);
        sensor->set_aec2(sensor, 0);
    }
    // quirc_decode needs ~20 KB of stack: keep it in PSRAM like the SSH task (no flash access here).
    xTaskCreateWithCaps(decoder_task, "qr", 24 * 1024, NULL, 4, &D.task, MALLOC_CAP_SPIRAM);
    ESP_LOGI(TAG, "scanning");

    unsigned nulls = 0, frames = 0;
    TickType_t last_beat = xTaskGetTickCount();
    char hint[64];
    while (!D.found) {
        TickType_t now = xTaskGetTickCount();
        if (now - last_beat > pdMS_TO_TICKS(5000)) {
            ESP_LOGI(TAG, "alive: %u preview frames in 5 s, %u decoded, null grabs %u", frames, D.frame, nulls);
            last_beat = now;
            frames = 0;
            D.frame = 0;
        }
        camera_fb_t *fb = esp_camera_fb_get();
        if (!fb) {
            if (nulls++ % 20 == 0) ESP_LOGW(TAG, "frame grab failed (%u)", nulls);
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        if (fb->width == W && fb->height == H) {
            if (!D.busy) {  // hand the decoder a copy; it works while the preview carries on
                memcpy(D.work, fb->buf, W * H);
                D.busy = true;
                xSemaphoreGive(D.go);
            }
            for (int y = 0; y < 120; y++)
                for (int x = 0; x < 160; x++) preview[y * 160 + x] = fb->buf[(y * H / 120) * W + x * W / 160];
            pv_guide(preview);
            seen_t s = D.seen;
            if (s.grid && now - s.at < pdMS_TO_TICKS(1500))
                for (int k = 0; k < 4; k++) pv_line(preview, s.x[k] * 160 / W, s.y[k] * 120 / H, s.x[(k + 1) % 4] * 160 / W, s.y[(k + 1) % 4] * 120 / H);
            herdr_ui_preview(preview, 160, 120);
            if (frames++ % 3 == 0) herdr_ui_scan_status(aim_hint(hint, sizeof(hint)));
        }
        esp_camera_fb_return(fb);
        vTaskDelay(1);
    }
    ok = true;
    D.quit = true;
    xSemaphoreGive(D.go);
    xSemaphoreTake(D.done, portMAX_DELAY);
    vTaskDeleteWithCaps(D.task);
    esp_camera_deinit();
    camera_power(false);
out:
    D.out = NULL;
    uint8_t *work = D.work;  // /frame may still be reading it for a moment: debug endpoint, harmless garbage at worst
    D.work = NULL;
    heap_caps_free(work);
    if (D.q) quirc_destroy(D.q);
    if (D.qf) quirc_destroy(D.qf);
    free(D.data);
    free(preview);
    if (D.go) vSemaphoreDelete(D.go);
    if (D.done) vSemaphoreDelete(D.done);
    return ok;
}
